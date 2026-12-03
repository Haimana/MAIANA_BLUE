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

#include "config.h"
#include "RadioManager.hpp"
#include "RXPacketProcessor.hpp"
#include "DataTerminal.hpp"
#include "TXScheduler.hpp"
#include "GPS.hpp"
#include "LEDManager.hpp"
#include "CommandProcessor.hpp"
#include "UartQuiet.hpp"
#include "bsp.hpp"


void jump_to_bootloader()
{
  typedef void (*pFunction)(void);
  pFunction systemBootloader;

  /**
   * System bootloader for L4xx series resides at 0x1fff0000,
   * so the first 4 bytes contain the stack pointer and the next 4 contain the
   * program counter
   */
  systemBootloader = (pFunction) (*((uint32_t *)(0x1fff0004)));
  uint32_t *pp = (uint32_t*)0x1fff0000;
  uint32_t msp = *pp;
  __set_MSP(msp);

  // That's it, jump!
  systemBootloader();
}

void mainLoop()
{
  bool cliBootMode = *(uint32_t*)BOOTMODE_ADDRESS == CLI_FLAG_MAGIC;

#if ENABLE_WDT
  // 4.6.3: start the IWDG (~2 s) before any radio/GNSS bring-up, so a stall
  // there (radio SPI, fault) ends in a reset instead of a dead board with the
  // RF switch control left low. Refreshed between the slow init steps below.
  bsp_start_wdt();
#endif

  EventPool &pool = EventPool::instance();
  pool.init();
  EventQueue &queue = EventQueue::instance();
  queue.init();
  Configuration &config = Configuration::instance();
  config.init();
  DataTerminal::instance().init();
  CommandProcessor::instance().init();
  RXPacketProcessor packetProcessor;
  GPS::instance().init();
  TXPacketPool::instance().init();
  TXScheduler::instance().init();
  bsp_refresh_wdt();
  RadioManager::instance().init();      // refreshes the IWDG internally
  LEDManager::instance().init();
  bsp_refresh_wdt();

  if ( !cliBootMode )
    {
      // 4.6.5: GNSS comes up even if a radio failed at boot (before: dead
      // board without GPS until `gps on`); RadioManager recovers by reboot.
      GPS::instance().enable();         // 300 ms GNSS power cycle
      bsp_refresh_wdt();
      if ( RadioManager::instance().initialized() )
        RadioManager::instance().start();
      else
        RadioManager::instance().scheduleBootRecovery();
    }
  else
    {
      DataTerminal::instance().write("\r\n\r\nCLI mode. Send the 'reboot' command or cycle power to exit.\r\n");
    }

  *(uint32_t*)BOOTMODE_ADDRESS = 0;

#if ENABLE_WDT
  bsp_refresh_wdt();
#endif
  while (1)
    {
      GPS::instance().pollRX();
      UartQuiet::instance().poll();
      EventQueue::instance().dispatch();
      RadioManager::instance().poll();
      GPS::instance().drainEcho();
      UartQuiet::instance().poll();
#if ENABLE_WDT
      bsp_refresh_wdt();
#endif
      // Catch the ~few-ms post-CCA window. WFI across it plus a GNSS
      // burst / AIVDM hold is what pushed max_out_lat_ms to ~0.5 s.
      if ( !UartQuiet::instance().shouldSpin() && !GPS::instance().echoPending() )
        __WFI();
    }
}


int main(void)
{
  if ( *(uint32_t*)BOOTMODE_ADDRESS == DFU_FLAG_MAGIC )
    {
      *(uint32_t*)BOOTMODE_ADDRESS = 0;
      jump_to_bootloader();
    }

  // This is for debugging imprecise bus faults
  //*(uint8_t *)0xe000ed08 |= 2;

  bsp_hw_init();
  mainLoop();
  return 1;
}
