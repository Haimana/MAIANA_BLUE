/*
  MAIANA Blue firmware (4.6.4): bench RX test (`rxtest`). See RXTest.hpp.
*/

#include "RXTest.hpp"
#include "RadioManager.hpp"
#include "RadioState.hpp"
#include "DataTerminal.hpp"
#include "CircularQueue.hpp"
#include "Utils.hpp"
#include "config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stm32l4xx_hal.h>

volatile uint8_t gRXTestIC = 0;

RXTest &RXTest::instance()
{
  static RXTest __instance;
  return __instance;
}

RXTest::RXTest()
: mMode(IDLE), mIC(0), mChip(0), mSavedCh(CH_87), mSavedNext(CH_87), mOutdiv(24), mPresc(2),
  mOffsetX10(1340), mFreq(0), mTuneTick(0), mDeadline(0), mTimeoutS(0), mLastSample(0),
  mLastReport(0), mN(0), mSum(0), mMin(0xff), mMax(0), mLast(0),
  mStart(0), mStop(0), mStep(0), mDwell(0), mIdx(0), mPoints(0)
{
  memset(mSavedFreq, 0, sizeof mSavedFreq);
}

static void fmtX10(char *b, size_t n, int32_t v)
{
  const char *sign = "";
  if ( v < 0 )
    {
      sign = "-";
      v = -v;
    }
  snprintf(b, n, "%s%ld.%ld", sign, (long)(v / 10), (long)(v % 10));
}

void RXTest::emit(char *line)
{
  Utils::completeNMEA(line);
  DataTerminal::instance().write(line);
}

static void rxErr(const char *msg)
{
  DataTerminal::instance().write("ERROR: rxtest: ");
  DataTerminal::instance().write(msg);
  DataTerminal::instance().write("\r\n");
}

// Strict decimal token -> uint32 (no sign, no junk)
static bool parseU32(const char *t, uint32_t &out)
{
  if ( !t || !*t )
    return false;
  uint64_t v = 0;
  for ( const char *p = t; *p; ++p )
    {
      if ( *p < '0' || *p > '9' )
        return false;
      v = v * 10u + (uint64_t)(*p - '0');
      if ( v > 0xffffffffull )
        return false;
    }
  out = (uint32_t)v;
  return true;
}

static bool parseChip(const char *t, uint8_t &ic)
{
  if ( strcmp(t, "rx") == 0 )
    ic = 2;
  else if ( strcmp(t, "tx") == 0 )
    ic = 1;
  else
    return false;
  return true;
}

static bool freqOK(uint32_t hz)
{
  return hz >= RXTEST_MIN_HZ && hz <= RXTEST_MAX_HZ;
}

void RXTest::resetStats()
{
  mN = 0;
  mSum = 0;
  mMin = 0xff;
  mMax = 0;
  mLast = 0;
}

/**
 * Attach to a chip: block TX, save its synthesizer base and AIS channel,
 * detach it from the bit-clock / slot interrupts.
 */
bool RXTest::begin(uint8_t ic)
{
  RadioManager &rm = RadioManager::instance();
  if ( !rm.initialized() || !rm.getTransceiver() || !rm.getReceiver() )
    {
      rxErr("radio not initialized");
      return false;
    }

  Receiver *chip = (ic == 1) ? (Receiver*)rm.getTransceiver() : rm.getReceiver();
  uint8_t freq[4], band = 0, comp = 0;
  {
    PrimaskGuard lock;
    if ( gRadioState == RADIO_TRANSMITTING )
      {
        rxErr("TX in progress, retry");
        return false;
      }
    gTXInhibit = true;
    __DSB();
    rm.getTransceiver()->dropPendingTXPacket();

    if ( !chip->getProperties(0x40, 0x00, 4, freq) ||       // FREQ_CONTROL_INTE, FRAC_2..0
         !chip->getProperties(0x20, 0x51, 1, &band) ||      // MODEM_CLKGEN_BAND
         !chip->getProperties(0x20, 0x4E, 1, &comp) )       // MODEM_RSSI_COMP
      {
        gTXInhibit = false;
        rxErr("RF IC not answering");
        return false;
      }
    static const uint8_t outdiv[8] = { 4, 6, 8, 12, 16, 24, 24, 24 };
    mOutdiv = outdiv[band & 0x07];
    mPresc = (band & 0x08) ? 2 : 4;
    mOffsetX10 = (int16_t)(((comp & 0x7f) + 70) * 10);
    memcpy(mSavedFreq, freq, sizeof mSavedFreq);
    mSavedCh = chip->channel();
    mSavedNext = chip->nextChannel();
    mChip = chip;
    mIC = ic;
    gRXTestIC = ic;
    __DSB();
  }
  rm.flushTXQueue();
  return true;
}

/**
 * Synthesizer: RF = (INTE + FRAC / 2^19) * presc * XO / outdiv, FRAC in [2^19, 2^20).
 */
bool RXTest::tune(uint32_t hz)
{
  const uint64_t div = (uint64_t)mPresc * RXTEST_XO_HZ;
  const uint64_t fx = ((uint64_t)hz * mOutdiv * 524288ull + div / 2u) / div;
  const uint32_t inte = (uint32_t)(fx >> 19) - 1u;
  const uint32_t frac = (uint32_t)(fx - ((uint64_t)inte << 19));
  if ( inte > 0x7f || frac < 0x80000u || frac > 0xfffffu )
    return false;
  uint8_t d[4] = { (uint8_t)inte, (uint8_t)(frac >> 16), (uint8_t)(frac >> 8), (uint8_t)frac };

  bool ok;
  {
    PrimaskGuard lock;
    ok = mChip->setProperties(0x40, 0x00, 4, d) && mChip->startRXChannel(0);
  }
  mFreq = hz;
  mTuneTick = HAL_GetTick();
  mLastSample = mTuneTick;
  mLastReport = mTuneTick;
  resetStats();
  return ok;
}

void RXTest::sample()
{
  uint8_t r;
  {
    PrimaskGuard lock;
    r = mChip->readRSSI();
  }
  if ( mChip->ctsFailed() )
    return;
  mLast = r;
  mSum += r;
  ++mN;
  if ( r < mMin )
    mMin = r;
  if ( r > mMax )
    mMax = r;
}

/**
 * Restore the chip exactly: saved FREQ_CONTROL bytes, START_RX on the saved
 * AIS channel (GPIOs reconfigured for RX), pending channel switch, then
 * re-attach it to the interrupts and lift the TX block.
 */
void RXTest::finish(const char *reason)
{
  if ( mMode == IDLE )
    return;
  {
    PrimaskGuard lock;
    if ( !mChip->ctsFailed() )
      {
        mChip->setProperties(0x40, 0x00, 4, mSavedFreq);
        mChip->startReceiving(mSavedCh, true);
        if ( mSavedNext != mSavedCh )
          mChip->switchToChannel(mSavedNext);
      }
    gRXTestIC = 0;
    mMode = IDLE;
    __DSB();
    gTXInhibit = false;
  }
  char line[40];
  snprintf(line, sizeof line, "$PARXI,OFF,%s*", reason);
  emit(line);
}

void RXTest::reportPoint()
{
  char cur[12], avg[12], mn[12], mx[12], line[96];
  fmtX10(cur, sizeof cur, (int32_t)mLast * 5 - mOffsetX10);
  fmtX10(avg, sizeof avg, (int32_t)(((uint64_t)mSum * 5u + mN / 2u) / mN) - mOffsetX10);
  fmtX10(mn, sizeof mn, (int32_t)mMin * 5 - mOffsetX10);
  fmtX10(mx, sizeof mx, (int32_t)mMax * 5 - mOffsetX10);
  snprintf(line, sizeof line, "$PARXT,%lu,%u,%s,%s,%lu,%s,%s,%s*", (unsigned long)mFreq,
      (unsigned)mLast, cur, avg, (unsigned long)mN, mn, mx, chipName());
  emit(line);
}

void RXTest::reportSweep()
{
  char ar[12], avg[12], mn[12], mx[12], line[112];
  if ( mN )
    {
      fmtX10(ar, sizeof ar, (int32_t)(((uint64_t)mSum * 10u + mN / 2u) / mN));
      fmtX10(avg, sizeof avg, (int32_t)(((uint64_t)mSum * 5u + mN / 2u) / mN) - mOffsetX10);
      fmtX10(mn, sizeof mn, (int32_t)mMin * 5 - mOffsetX10);
      fmtX10(mx, sizeof mx, (int32_t)mMax * 5 - mOffsetX10);
    }
  else
    {
      ar[0] = avg[0] = mn[0] = mx[0] = 0;
    }
  snprintf(line, sizeof line, "$PARXS,%lu,%lu,%u,%s,%u,%s,%s,%s,%lu*", (unsigned long)mIdx,
      (unsigned long)mFreq, mN ? (unsigned)mMin : 0u, ar, (unsigned)mMax, mn, avg, mx,
      (unsigned long)mN);
  emit(line);
}

void RXTest::poll()
{
  if ( mMode == IDLE )
    return;

  if ( mChip->ctsFailed() )
    {
      finish("ERR");      // RadioManager reports $PAIERR,RFIC and reboots
      return;
    }

  const uint32_t now = HAL_GetTick();
  if ( (int32_t)(now - mDeadline) >= 0 )
    {
      finish("TIMEOUT");
      return;
    }

  if ( now - mTuneTick < RXTEST_SETTLE_MS )
    return;

  if ( mMode == POINT )
    {
      if ( now - mLastSample >= RXTEST_SAMPLE_MS )
        {
          mLastSample = now;
          sample();
        }
      if ( mN && now - mLastReport >= RXTEST_REPORT_MS )
        {
          mLastReport = now;
          reportPoint();
        }
      return;
    }

  // SWEEP
  if ( now != mLastSample )
    {
      mLastSample = now;
      sample();
    }
  if ( now - mTuneTick >= RXTEST_SETTLE_MS + mDwell )
    {
      reportSweep();
      if ( ++mIdx >= mPoints )
        {
          finish("DONE");
          return;
        }
      if ( !tune(mStart + mIdx * mStep) )
        finish("ERR");
    }
}

/*
 * rxtest <freq_hz> [seconds] [rx|tx]
 * rxtest sweep <start_hz> <stop_hz> <step_hz> <dwell_ms> [rx|tx]
 * rxtest stop
 * rxtest?
 */
void RXTest::command(const char *args)
{
  char buf[80];
  strlcpy(buf, args ? args : "", sizeof buf);
  char *tok[8];
  int n = 0;
  for ( char *p = strtok(buf, " \t"); p && n < 8; p = strtok(NULL, " \t") )
    tok[n++] = p;

  char line[96];

  if ( n == 1 && strcmp(tok[0], "?") == 0 )
    {
      if ( mMode == IDLE )
        snprintf(line, sizeof line, "$PARXI,IDLE*");
      else
        snprintf(line, sizeof line, "$PARXI,ACTIVE,%s,%s,%lu,%lu*", chipName(),
            mMode == POINT ? "POINT" : "SWEEP", (unsigned long)mFreq,
            (unsigned long)((mDeadline - HAL_GetTick()) / 1000u));
      emit(line);
      return;
    }

  if ( n == 1 && strcmp(tok[0], "stop") == 0 )
    {
      if ( mMode == IDLE )
        {
          snprintf(line, sizeof line, "$PARXI,IDLE*");
          emit(line);
        }
      else
        finish("STOP");
      return;
    }

  if ( n >= 1 && strcmp(tok[0], "sweep") == 0 )
    {
      uint32_t start, stop, step, dwell;
      uint8_t ic = 2;
      if ( (n != 5 && n != 6) || !parseU32(tok[1], start) || !parseU32(tok[2], stop) ||
           !parseU32(tok[3], step) || !parseU32(tok[4], dwell) || (n == 6 && !parseChip(tok[5], ic)) )
        {
          rxErr("usage: rxtest sweep <start_hz> <stop_hz> <step_hz> <dwell_ms> [rx|tx]");
          return;
        }
      if ( !freqOK(start) || !freqOK(stop) || stop < start || step == 0 ||
           dwell < RXTEST_MIN_DWELL_MS || dwell > RXTEST_MAX_DWELL_MS )
        {
          rxErr("range 136000000-180000000 Hz, start<=stop, step>0, dwell 10-5000 ms");
          return;
        }
      const uint32_t points = (stop - start) / step + 1u;
      const uint64_t ms = (uint64_t)points * (dwell + RXTEST_SETTLE_MS + 20u);
      if ( points > RXTEST_MAX_POINTS || ms > (uint64_t)RXTEST_MAX_S * 1000u )
        {
          rxErr("too many points (max 4001 and 600 s total)");
          return;
        }
      if ( mMode != IDLE )
        finish("STOP");
      if ( !begin(ic) )
        return;
      mStart = start;
      mStop = stop;
      mStep = step;
      mDwell = dwell;
      mPoints = points;
      mIdx = 0;
      mMode = SWEEP;
      mTimeoutS = (uint32_t)(ms / 1000u) + 5u;
      mDeadline = HAL_GetTick() + mTimeoutS * 1000u;
      snprintf(line, sizeof line, "$PARXI,ON,%s,SWEEP,%lu,%lu,%lu,%lu,%lu*", chipName(),
          (unsigned long)start, (unsigned long)stop, (unsigned long)step,
          (unsigned long)dwell, (unsigned long)points);
      emit(line);
      if ( !tune(start) )
        finish("ERR");
      return;
    }

  // rxtest <freq_hz> [seconds] [rx|tx]
  uint32_t hz = 0, secs = RXTEST_DEFAULT_S;
  uint8_t ic = 2;
  bool ok = n >= 1 && n <= 3 && parseU32(tok[0], hz);
  if ( ok && n >= 2 )
    {
      if ( !parseU32(tok[1], secs) )
        ok = (n == 2) && parseChip(tok[1], ic);      // rxtest <freq> tx
      else if ( n == 3 )
        ok = parseChip(tok[2], ic);
    }
  if ( !ok )
    {
      rxErr("usage: rxtest <freq_hz> [seconds] [rx|tx] | sweep ... | stop | ?");
      return;
    }
  if ( !freqOK(hz) || secs == 0 || secs > RXTEST_MAX_S )
    {
      rxErr("range 136000000-180000000 Hz, 1-600 s");
      return;
    }

  if ( mMode == SWEEP || (mMode == POINT && ic != mIC) )
    finish("STOP");

  const bool retune = (mMode == POINT);
  if ( !retune && !begin(ic) )
    return;

  mMode = POINT;
  mTimeoutS = secs;
  mDeadline = HAL_GetTick() + secs * 1000u;
  snprintf(line, sizeof line, "$PARXI,%s,%s,%s%lu,%lu*", retune ? "TUNE" : "ON", chipName(),
      retune ? "" : "POINT,", (unsigned long)hz, (unsigned long)secs);
  emit(line);
  if ( !tune(hz) )
    finish("ERR");
}
