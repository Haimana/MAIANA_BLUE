/*
  Copyright (c) 2016-2020 Peter Antypas

  This file is part of the MAIANA™ transponder firmware.

  The firmware is free software: you can redistribute it and/or modify
  it under the terms of the GNU General Public License as published by
  the Free Software Foundation, either version 3 of the License, or
  (at your option) any later version.

  This program is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
  GNU General Public License for more details.

  You should have received a copy of the GNU General Public License
  along with this program.  If not, see <https://www.gnu.org/licenses/>
 */


#include "RadioManager.hpp"
#include "NoiseFloorDetector.hpp"
#include "Configuration.hpp"
#include "RadioState.hpp"
#include "bsp.hpp"
#include "TXErrors.h"
#include "CircularQueue.hpp"
#include "EventQueue.hpp"
#include "Utils.hpp"
#include "RXTest.hpp"
#include <stdio.h>

void rxClockCB();
void trxClockCB();


RadioManager &RadioManager::instance()
{
  static RadioManager __instance;
  return __instance;
}

RadioManager::RadioManager()
: mTXQueue(4)
{
  mTransceiverIC = NULL;
  mReceiverIC = NULL;
  mInitializing = true;
  mUTC = 0;
  mPALevelPending = false;
  mPendingPALevel = 0;
  EventQueue::instance().addObserver(this, CLOCK_EVENT);
}

bool RadioManager::initialized()
{
  return !mInitializing;
}

/**
 * Bring one RF IC up: configure it, and if it does not answer (no POR, or no
 * CTS during configuration) give it a fresh power-on reset and configure it
 * again, up to RFIC_INIT_ATTEMPTS times in total (4.6.5). A single missed
 * POR/CTS after a soft reboot no longer leaves the board without radios and GNSS.
 * Each step is shorter than the ~2 s IWDG period; the IWDG is fed in between.
 */
static bool bringUpIC(Receiver *ic)
{
  for ( int attempt = 0; attempt < RFIC_INIT_ATTEMPTS; ++attempt )
    {
      if ( attempt > 0 )
        {
          bsp_refresh_wdt();
          HAL_Delay(20);
          ic->recover();
        }
      bsp_refresh_wdt();
      if ( ic->isResponsive() )
        {
          ic->init();
          if ( !ic->ctsFailed() )
            return true;
        }
    }
  return false;
}

void RadioManager::init()
{
  NoiseFloorDetector::instance();
  mTransceiverIC = new Transceiver(SDN1_PORT, SDN1_PIN,
      CS1_PORT, CS1_PIN,
      TRX_IC_DATA_PORT, TRX_IC_DATA_PIN,
      TRX_IC_CLK_PORT, TRX_IC_CLK_PIN, 0);
  bool ok1 = bringUpIC(mTransceiverIC);
  if ( !ok1 )
    reportError(1);     // still no POR / CTS after all attempts

  bsp_refresh_wdt();

  mReceiverIC = new Receiver(SDN2_PORT, SDN2_PIN,
      CS2_PORT, CS2_PIN,
      RX_IC_DATA_PORT, RX_IC_DATA_PIN,
      RX_IC_CLK_PORT, RX_IC_CLK_PIN, 1);
  bool ok2 = bringUpIC(mReceiverIC);
  if ( !ok2 )
    reportError(2);

  bsp_refresh_wdt();

  if ( ok1 && ok2 )
    mInitializing = false;
}

/**
 * The radios did not come up at boot even after the retries (4.6.5). The
 * caller keeps GNSS and CLI alive; a reboot is scheduled so a transient fault
 * recovers without a power cycle (RFIC_BOOT_RECOVERY_MS after boot, once per boot).
 */
void RadioManager::scheduleBootRecovery()
{
  if ( mInitializing && mBootRecoveryAt == 0 )
    mBootRecoveryAt = HAL_GetTick() + RFIC_BOOT_RECOVERY_MS;
}

void RadioManager::setXOTrimValue(uint8_t value)
{
  // Bit-clock interrupts use the radio SPI too; keep them out while we talk to U1/U2.
  PrimaskGuard lock;
  if ( mTransceiverIC )
    mTransceiverIC->setXOTrimValue(value);

  if ( mReceiverIC )
    mReceiverIC->setXOTrimValue(value);
}

void RadioManager::transmitCW(VHFChannel channel)
{
  if ( mTransceiverIC )
    mTransceiverIC->transmitCW(channel);
}

void RadioManager::stopTX()
{
  if ( !mTransceiverIC )
    return;
  if ( gRXTestIC == 1 )
    return;       // U1 is tuned by rxtest (it cannot be transmitting)

  // Bit-clock interrupts use the radio SPI too; keep them out while we talk to U1.
  PrimaskGuard lock;
  if ( gRadioState == RADIO_TRANSMITTING )
    {
      if ( !mTransceiverIC->abortTransmission() )
        mTXWdtShutdown = true;      // U1 did not answer: recover by reboot (poll())
    }
  else
    {
      mTransceiverIC->startReceiving(CH_87, true);
    }
}

void RadioManager::start()
{
  configureInterrupts();
  if ( mTransceiverIC )
    mTransceiverIC->startReceiving(CH_87, true);

  if ( mReceiverIC )
    mReceiverIC->startReceiving(CH_88, true);

  GPS::instance().setDelegate(this);
}

void RadioManager::stop()
{
  // TODO: Implement this
}

void RadioManager::reportError(int chipId)
{
  Event *e = EventPool::instance().newEvent(PROPR_NMEA_SENTENCE);
  if ( !e )
    return;

  sprintf(e->nmeaBuffer.sentence, "$PAIERR,RFIC,%d*", chipId);
  Utils::completeNMEA(e->nmeaBuffer.sentence);
  EventQueue::instance().push(e);
}

void txWdtCB();

void RadioManager::configureInterrupts()
{
  bsp_set_trx_clk_callback(trxClockCB);
  bsp_set_rx_clk_callback(rxClockCB);
  bsp_set_tx_wdt_callback(txWdtCB);
}

uint8_t RadioManager::defaultPALevel()
{
  if ( mTransceiverIC )
    return mTransceiverIC->defaultPALevel();

  pa_params pwr;
  Transceiver::paDefaults(0, pwr);
  return pwr.pa_level;
}

bool RadioManager::isTXBusy()
{
  if ( gRadioState == RADIO_TRANSMITTING )
    return true;
  return mTransceiverIC && mTransceiverIC->assignedTXPacket();
}

bool RadioManager::paApplyBlocked() const
{
  if ( gRadioState == RADIO_TRANSMITTING )
    return true;
  if ( mTransceiverIC && mTransceiverIC->assignedTXPacket() )
    return true;
  return false;
}

void RadioManager::applyPendingPALevel()
{
  if ( !mPALevelPending )
    return;
  if ( paApplyBlocked() || !mTransceiverIC )
    return;
  if ( mTransceiverIC->applyPALevel(mPendingPALevel) )
    mPALevelPending = false;
}

void RadioManager::poll()
{
  serviceRFICHealth();
  serviceTXWatchdog();
  applyPendingPALevel();
  RXTest::instance().poll();
}

/**
 * Drop every queued (not yet assigned) TX packet. Used while rxtest runs.
 */
void RadioManager::flushTXQueue()
{
  TXPacket *packet = NULL;
  while ( mTXQueue.pop(packet) )
    {
      if ( packet )
        TXPacketPool::instance().deleteTXPacket(packet);
      packet = NULL;
    }
}

void txWdtCB()
{
  RadioManager::instance().onTXWatchdog();
}

void RadioManager::onTXWatchdog()
{
  if ( !mTransceiverIC )
    return;
  if ( !mTransceiverIC->abortTransmission() )
    mTXWdtShutdown = true;
  mTXWdtCount = mTXWdtCount + 1;
}

/**
 * Main context (4.6.3): a CTS timeout while running means an RF IC stopped
 * answering. Before 4.6.3 the firmware spun forever in sendCmd() and the IWDG
 * reset the board; now report $PAIERR,RFIC,<n> and reboot shortly after.
 */
void RadioManager::serviceRFICHealth()
{
  if ( mInitializing )
    {
      // Boot failure (4.6.5): reboot once after RFIC_BOOT_RECOVERY_MS
      if ( mBootRecoveryAt != 0 && (int32_t)(HAL_GetTick() - mBootRecoveryAt) >= 0 )
        bsp_reboot();
      return;
    }
  if ( mRFICFailReported )
    return;

  int chip = 0;
  if ( mTransceiverIC && mTransceiverIC->ctsFailed() )
    chip = 1;
  else if ( mReceiverIC && mReceiverIC->ctsFailed() )
    chip = 2;
  if ( chip == 0 )
    return;

  mRFICFailReported = true;
  reportError(chip);
  mRebootPending = true;
}

/**
 * Main context: report TX watchdog events and, if U1 had to be shut down,
 * reboot shortly after so the message gets out first.
 */
void RadioManager::serviceTXWatchdog()
{
  const uint32_t count = mTXWdtCount;
  if ( count != mTXWdtReported )
    {
      mTXWdtReported = count;
      Event *e = EventPool::instance().newEvent(PROPR_NMEA_SENTENCE);
      if ( e )
        {
          snprintf(e->nmeaBuffer.sentence, sizeof e->nmeaBuffer.sentence, "$PAIERR,TXWDT,%lu,%u*",
              (unsigned long)count, mTXWdtShutdown ? 1u : 0u);
          Utils::completeNMEA(e->nmeaBuffer.sentence);
          EventQueue::instance().push(e);
        }
    }

  if ( mTXWdtShutdown || mRebootPending )
    {
      if ( mRebootAt == 0 )
        mRebootAt = HAL_GetTick() + 500u;
      else if ( (int32_t)(HAL_GetTick() - mRebootAt) >= 0 )
        bsp_reboot();
    }
}

bool RadioManager::applyPALevel(uint8_t level)
{
  mPendingPALevel = level;
  if ( !mTransceiverIC )
    {
      mPALevelPending = false;
      return true;
    }
  if ( paApplyBlocked() || !mTransceiverIC->applyPALevel(level) )
    {
      mPALevelPending = true;
      return false;
    }
  mPALevelPending = false;
  return true;
}

void RadioManager::processEvent(const Event &e)
{
  applyPendingPALevel();
  mUTC = e.clock.utc;

  if ( mStartTime == 0 )
    {
      mStartTime = mUTC;
    }

  if ( gTXInhibit )
    {
      // rxtest running (4.6.4): nothing is assigned or transmitted
      flushTXQueue();
    }
  else if ( !mTXQueue.empty() && mTransceiverIC->assignedTXPacket() == NULL )
    {
      // There is no current TX operation pending, so we assign one
      TXPacket *packet = NULL;
      mTXQueue.pop(packet);
      ASSERT(packet);

      VHFChannel txChannel = packet->channel();

      // Do we need to swap channels?
      if ( txChannel != mTransceiverIC->channel() )
        {
          // The receiver needs to be explicitly told to switch channels
          if ( mReceiverIC )
            mReceiverIC->switchToChannel(alternateChannel(txChannel));
        }

      // The transceiver will switch channel if the packet channel is different
      mTransceiverIC->assignTXPacket(packet);
    }
  else if ( Configuration::instance().isHourlyRebootEnabled() &&
            mUTC - mStartTime >= 3600 )
    {
      /**
       * For some reason, RX performance seems to go downhill after many hours
       * of continuous operation, so the easiest remedy is to reboot every hour.
       * Optional via `hourlyreboot on|off` (default on).
       */

      bsp_reboot();
    }

}

VHFChannel RadioManager::alternateChannel(VHFChannel channel)
{
  // TODO: Delegate this to the ChannelManager
  return channel == CH_88 ? CH_87 : CH_88;
}

void RadioManager::onBitClock(uint8_t ic)
{
  if ( mInitializing )
    return;

  if ( ic == gRXTestIC )
    return;       // chip tuned by rxtest: no AIS RX / TX processing

  if ( ic == 1 && mTransceiverIC )
    mTransceiverIC->onBitClock();
  else if ( mReceiverIC )
    mReceiverIC->onBitClock();
}

void RadioManager::timeSlotStarted(uint32_t slotNumber)
{
  if ( mInitializing )
    return;

  if ( gRXTestIC != 1 )
    mTransceiverIC->timeSlotStarted(slotNumber);
  if ( gRXTestIC != 2 )
    mReceiverIC->timeSlotStarted(slotNumber);
}

void RadioManager::scheduleTransmission(TXPacket *packet)
{
  if ( gTXInhibit )
    {
      TXPacketPool::instance().deleteTXPacket(packet);    // rxtest running
      return;
    }

#if REPORT_TX_SCHEDULING
  Event *e = EventPool::instance().newEvent(PROPR_NMEA_SENTENCE);
#endif
  if ( !mTXQueue.push(packet) )
    {
#if REPORT_TX_SCHEDULING
      if ( e )
        {
          sprintf(e->nmeaBuffer.sentence, "$PAISCHTX,%s,%d*", packet->messageType(), TX_QUEUE_FULL);
          Utils::completeNMEA(e->nmeaBuffer.sentence);
          EventQueue::instance().push(e);
        }
#endif
      TXPacketPool::instance().deleteTXPacket(packet);
    }
#if REPORT_TX_SCHEDULING
  else
    {
      if ( e )
        {
          sprintf(e->nmeaBuffer.sentence, "$PAISCHTX,%s,%d*", packet->messageType(), TX_NO_ERROR);
          Utils::completeNMEA(e->nmeaBuffer.sentence);
          EventQueue::instance().push(e);
        }
    }
#endif
}

void RadioManager::sendTestPacketNow(TXPacket *packet)
{
  sendTestPacketNow(packet, 0, false);
}

void RadioManager::sendTestPacketNow(TXPacket *packet, uint32_t wdtMs, bool simulateUnresponsive)
{
  if ( gTXInhibit )
    {
      TXPacketPool::instance().deleteTXPacket(packet);    // rxtest running
      return;
    }

  if ( mTransceiverIC )
    {
      mTransceiverIC->setTXWatchdogTest(wdtMs, simulateUnresponsive);
      mTransceiverIC->assignTXPacket(packet);
    }
}

void rxClockCB()
{
  RadioManager::instance().onBitClock(2);
}

void trxClockCB()
{
  RadioManager::instance().onBitClock(1);
}



