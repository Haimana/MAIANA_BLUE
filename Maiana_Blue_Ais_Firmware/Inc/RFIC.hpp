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


#ifndef RFIC_HPP_
#define RFIC_HPP_

#include <inttypes.h>
#include <stm32l4xx_hal.h>


/*
 * Upper bound for one CTS wait (READ_CMD_BUFF polls, ~2 SPI bytes each, a few
 * us per poll at 10 MHz SPI + HAL): roughly 60-250 ms, far above the slowest
 * Si446x command (POWER_UP / patch, a few ms). Only reached if the chip is
 * dead or unpowered; replaces the old unbounded wait.
 */
#define RFIC_CTS_MAX_POLLS 20000
/* 4.6.5: attempts (power-on reset + configure) per RF IC at boot, and the delay
 * after which a board whose radios still failed reboots itself (GNSS and CLI stay up meanwhile) */
#define RFIC_INIT_ATTEMPTS 3
#define RFIC_BOOT_RECOVERY_MS 60000u

typedef enum
{
  BIT_STATE_PREAMBLE_SYNC,
  BIT_STATE_IN_PACKET
} BitState;

class RFIC
{
public:
  RFIC(GPIO_TypeDef *sdnPort,
       uint32_t sdnPin,
       GPIO_TypeDef *csPort,
       uint32_t csPin,
       GPIO_TypeDef *dataPort,
       uint32_t dataPin,
       GPIO_TypeDef *clockPort,
       uint32_t clockPin,
       int chipId);

  virtual ~RFIC();

  void setRSSIAdjustment(short rssiAdj);
  uint16_t partNumber();
  bool isResponsive();
  bool recover();        // powerOnReset() + clear CTS failure state (4.6.5)

  void setXOTrimValue(uint8_t value);
  
  // Debug status methods
  bool getPORSuccess() const { return mPORSuccess; }
  uint16_t getPartNumber() const { return mPartNumber; }
  uint8_t readRSSI();
  bool checkStatus();

  // CTS timeout bookkeeping: once a CTS wait times out the IC is treated as
  // failed and further commands return false immediately (no repeated stalls,
  // also from interrupt context). RadioManager reports it and recovers.
  bool ctsFailed() const { return mCTSFailed; }
  uint32_t ctsTimeouts() const { return mCTSTimeouts; }

  // Bench RX test (rxtest, 4.6.4): raw property access and START_RX on an EZ
  // channel of the current FREQ_CONTROL base. Main context, interrupts masked.
  bool getProperties(uint8_t group, uint8_t start, uint8_t count, uint8_t *out);
  bool setProperties(uint8_t group, uint8_t start, uint8_t count, const uint8_t *data);
  bool startRXChannel(uint8_t channel);
protected:
  virtual void configure();
  bool sendCmd(uint8_t cmd, void* params, uint8_t paramLen, void* result, uint8_t resultLen);
  bool sendCmdNoWait(uint8_t cmd, void* params, uint8_t paramLen);
  bool pollCTS(uint32_t maxPolls);
  bool isInitialized();
  bool powerOnReset();
  bool isReceiving();
  virtual void configureGPIOsForRX() = 0;
private:
  bool readSPIResponse(void *data, uint8_t len);
  bool waitCTS(void *result, uint8_t resultLen);
  inline void spiOn();
  inline void spiOff();
protected:
  GPIO_TypeDef        *mSDNP;            // The MCU GPIO assigned to SDN for this IC (GPIOA, GPIOB or GPIOC)
  GPIO_TypeDef        *mCSPort;          // The MCU GPIO assigned to CS for this IC
  GPIO_TypeDef        *mDataPort;        // The MCU GPIO assigned to the RX/TX data pin of the IC
  GPIO_TypeDef        *mClockGPIO;       // The MCU GPIO assigned to the RX/TX clock of the IC
  uint32_t            mSDNPin;
  uint32_t            mCSPin;
  uint32_t            mDataPin;
  uint32_t            mClockPin;
  uint8_t             mLastNRZIBit;
  BitState            mBitState;
  uint32_t            mChipID;
  bool                mCTSPending = false;
  uint16_t            mPartNumber;
  bool                mPORSuccess = false;
  volatile bool       mCTSFailed = false;
  volatile uint32_t   mCTSTimeouts = 0;
};

#endif /* RFIC_HPP_ */
