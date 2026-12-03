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


#include "RFIC.hpp"
#include "radio_config.h"
#include "Utils.hpp"
#include "EZRadioPRO.h"
#include <string.h>
#include "bsp.hpp"
#include "Configuration.hpp"

RFIC::RFIC(GPIO_TypeDef *sdnPort,
    uint32_t sdnPin,
    GPIO_TypeDef *csPort,
    uint32_t csPin,
    GPIO_TypeDef *dataPort,
    uint32_t dataPin,
    GPIO_TypeDef *clockPort,
    uint32_t clockPin,
    int chipID)
{
  mSDNP = sdnPort;
  mCSPort = csPort;
  mDataPort = dataPort;
  mClockGPIO = clockPort;
  mPartNumber = 0;

  mSDNPin = sdnPin;
  mCSPin = csPin;
  mDataPin = dataPin;
  mClockPin = clockPin;

  mChipID = chipID;

  // 4.6.5: always a full power-on reset (SDN pulse), never trust the state a
  // chip was left in by the previous run (soft reboot keeps the IC powered).
  recover();
}

/**
 * Full power-on reset and clean CTS bookkeeping. Used by the constructor and
 * by RadioManager::init() to retry a chip that did not come up.
 */
bool RFIC::recover()
{
  mCTSFailed = false;
  mCTSPending = false;
  mPORSuccess = powerOnReset();
  return mPORSuccess;
}

RFIC::~RFIC()
{
}

inline void RFIC::spiOn()
{
  HAL_GPIO_WritePin(mCSPort, mCSPin, GPIO_PIN_RESET);
}

inline void RFIC::spiOff()
{
  HAL_GPIO_WritePin(mCSPort, mCSPin, GPIO_PIN_SET);
}

bool RFIC::isResponsive()
{
  return mPORSuccess;
}

/**
 * Bounded CTS wait (4.6.3). Reads the reply into result on success.
 * On timeout the IC is flagged as failed (see ctsFailed()).
 */
bool RFIC::waitCTS(void *result, uint8_t resultLen)
{
  for ( uint32_t i = 0; i < RFIC_CTS_MAX_POLLS; ++i )
    {
      if ( readSPIResponse(result, resultLen) )
        return true;
    }

  mCTSTimeouts = mCTSTimeouts + 1;
  mCTSFailed = true;
  return false;
}

bool RFIC::sendCmd(uint8_t cmd, void* params, uint8_t paramLen, void* result, uint8_t resultLen)
{
  if ( mCTSFailed )
    return false;

  if ( mCTSPending )
    {
      if ( !waitCTS(NULL, 0) )
        return false;
      mCTSPending = false;
    }

  //bsp_signal_high();
  spiOn();

  bsp_tx_spi_byte(cmd);

  if ( params )
    {
      uint8_t *b = (uint8_t*) params;
      for ( int i = 0; i < paramLen; ++i )
        {
          bsp_tx_spi_byte(b[i]);
        }
    }
  spiOff();
  //bsp_signal_low();

  //bsp_signal_high();
  if ( !waitCTS(result, resultLen) )
    return false;

  //bsp_signal_low();
  return true;
}

bool RFIC::sendCmdNoWait(uint8_t cmd, void* params, uint8_t paramLen)
{
  if ( mCTSFailed )
    return false;

  if ( mCTSPending )
    {
      if ( !waitCTS(NULL, 0) )
        return false;
      mCTSPending = false;
    }

  spiOn();

  bsp_tx_spi_byte(cmd);

  uint8_t *b = (uint8_t*) params;
  for ( int i = 0; i < paramLen; ++i )
    {
      bsp_tx_spi_byte(b[i]);
    }
  spiOff();
  mCTSPending = true;

  return true;
}


/**
 * Bounded CTS check (READ_CMD_BUFF), for recovery paths that must not hang
 * on an unresponsive chip. Returns true once CTS is seen; clears a pending
 * CTS from sendCmdNoWait() in that case.
 */
bool RFIC::pollCTS(uint32_t maxPolls)
{
  for ( uint32_t i = 0; i < maxPolls; ++i )
    {
      if ( readSPIResponse(NULL, 0) )
        {
          mCTSPending = false;
          return true;
        }
    }
  return false;
}

// This is borrowed from the dAISy project. Thank you Adrian :)
bool RFIC::readSPIResponse(void *data, uint8_t length)
{
  spiOn();
  bsp_tx_spi_byte(0x44);
  if ( bsp_tx_spi_byte(0) != 0xff )
    {
      spiOff();
      return false;
    }

  if ( data )
    {
      uint8_t* b = (uint8_t*) data;
      uint8_t i = 0;
      while (i < length)
        {
          b[i] = bsp_tx_spi_byte(0);
          ++i;
        }
    }

  spiOff();
  return true;
}

void RFIC::configure()
{
  PART_INFO_REPLY reply;
  memset(&reply, 0, sizeof reply);
  sendCmd(PART_INFO, nullptr, 0, &reply, sizeof reply);
  mPartNumber = reply.PartNumberH << 8 | reply.PartNumberL;

  uint8_t *radio_configuration = nullptr;
  switch(mPartNumber)
  {
  case 0x4467:
    radio_configuration = get_si4467_config_array();
    break;
  case 0x4460:
    radio_configuration = get_si4460_config_array();
    break;
  default:
    radio_configuration = get_si4463_config_array();
  }

  uint8_t *cfg = radio_configuration;
  while (*cfg)
    {                              // configuration array stops with 0
      uint8_t count = (*cfg++) - 1;           // 1st byte: number of bytes, incl. command
      uint8_t cmd = *cfg++;                   // 2nd byte: command
      if ( !sendCmd(cmd, cfg, count, NULL, 0) ) // send bytes to chip
        return;                               // no CTS: chip failed, RadioManager reports it
      cfg += count;                           // point at next line
    }

  if ( Configuration::instance().isXOTrimmed() )
    {
      setXOTrimValue(Configuration::instance().getXOTrimValue());
    }
}

void RFIC::setXOTrimValue(uint8_t value)
{
  SET_PROPERTY_PARAMS params = {0};
  params.Group          = 0;
  params.NumProperties  = 2;
  params.StartProperty  = 0;
  params.Data[0] = value;

  sendCmd(SET_PROPERTY, &params, sizeof params, NULL, 0);

}

uint16_t RFIC::partNumber()
{
  return mPartNumber;
}

bool RFIC::isInitialized()
{
  HAL_GPIO_WritePin(mSDNP, mSDNPin, GPIO_PIN_SET);
  HAL_Delay(10);
  HAL_GPIO_WritePin(mSDNP, mSDNPin, GPIO_PIN_RESET);
  HAL_Delay(100);

  CHIP_STATUS_REPLY chip_status;
  memset(&chip_status, 0, sizeof chip_status);
  if ( !sendCmd(GET_CHIP_STATUS, NULL, 0, &chip_status, sizeof chip_status) )
    return false;     // no CTS: not usable as-is, go through powerOnReset()
  if ( chip_status.Current & 0x08 )
    {
      return false;
    }
  else
    {
      return true;
    }
}

bool RFIC::powerOnReset()
{
  // Pull SDN high to shut down the IC
  HAL_GPIO_WritePin(mSDNP, mSDNPin, GPIO_PIN_SET);

  // Wait at least 10 microseconds (data sheet); HAL_Delay(5) is 5..6 ms
  HAL_Delay(5);

  // Pull SDN low and poll the status of GPIO1
  HAL_GPIO_WritePin(mSDNP, mSDNPin, GPIO_PIN_RESET);

  uint32_t start = HAL_GetTick();
  while ( HAL_GetTick() - start < 1000 )
    {
      if ( HAL_GPIO_ReadPin(mDataPort, mDataPin) == GPIO_PIN_SET )
        return true;
    }

  return false;
}

/**
 * This exhibits a lot of jitter, occassionally taking more than 100us to return
 */
uint8_t RFIC::readRSSI()
{
  MODEM_STATUS_REPLY s;
  if ( sendCmd(GET_MODEM_STATUS, NULL, 0, &s, sizeof s) )
    {
      return s.CurrentRSSI;
    }
  else
    {
      return 0;
    }
}

bool RFIC::getProperties(uint8_t group, uint8_t start, uint8_t count, uint8_t *out)
{
  if ( count == 0 || count > 16 )
    return false;
  GET_PROPERTY_REQUEST req;
  req.Group = group;
  req.NumProperties = count;
  req.StartProperty = start;
  return sendCmd(GET_PROPERTY, &req, sizeof req, out, count);
}

bool RFIC::setProperties(uint8_t group, uint8_t start, uint8_t count, const uint8_t *data)
{
  SET_PROPERTY_PARAMS p;
  if ( count == 0 || count > sizeof p.Data )
    return false;
  p.Group = group;
  p.NumProperties = count;
  p.StartProperty = start;
  memcpy(p.Data, data, count);
  return sendCmd(SET_PROPERTY, &p, (uint8_t)(3 + count), NULL, 0);
}

bool RFIC::startRXChannel(uint8_t channel)
{
  // Through READY so the synthesizer is re-tuned (and the VCO recalibrated)
  // from the FREQ_CONTROL base just written.
  uint8_t state = 0x03;     // READY
  if ( !sendCmd(CHANGE_STATE, &state, 1, NULL, 0) )
    return false;

  RX_OPTIONS options;
  memset(&options, 0, sizeof options);
  options.channel = channel;
  return sendCmd(START_RX, &options, sizeof options, NULL, 0);
}

bool RFIC::checkStatus()
{
  DEVICE_STATE s;
  if ( !sendCmd(REQ_DEVICE_STATE, NULL, 0, &s, sizeof s) )
    return false;
  if ( s.state != 8 && s.state != 7 )
    return false;
  else
    return true;
}





