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


#ifndef CONFIG_H_
#define CONFIG_H_

#include "radio_config.h"
#include "TXPowerSettings.h"


#define FW_REV                        "4.6.5"

// Message 18 true heading is dropped (511) when the last sample is older than this.
#define HEADING_MAX_AGE_MS            10000

/*
 * Defining this symbol forces all output (NMEA + debug) to a high-speed USART for tunneling to an application that demuxes it.
 * Multiplexed output is still ASCII, but every line of text begins with a message class in square brackets. Examples:
 *
 * [NMEA]!AIVDM,....
 * [DEBUG]GPS Initialized
 *
*/
//#define MULTIPLEXED_OUTPUT            1

#ifdef MULTIPLEXED_OUTPUT
#define DBG printf_serial
#else
#define DBG printf_null
#endif

// Some AIS messages can occupy 5 time slots. Nothing we care about exceeds 2 slots (2x256).
#define MAX_AIS_RX_PACKET_SIZE       512

// As a class B transponder, we never transmit anything bigger than 240 bits.
#define MAX_AIS_TX_PACKET_SIZE       256

// Maximum allowed backlog in TX queue
#define MAX_TX_PACKETS_IN_QUEUE        4

// Set to true to emit proprietary NMEA sentences for debugging TX scheduling. Not useful in production.
#define REPORT_TX_SCHEDULING           0

// nmea? / $PAINMEA counters and command. Off by default; integrity path stays on.
// Override with -DNMEA_DIAG=1 in platformio.ini build_flags.
#ifndef NMEA_DIAG
#define NMEA_DIAG                      0
#endif

// Set to true to force RSSI sampling at every SOTDMA timer slot on both channels
#define FULL_RSSI_SAMPLING             1

// Headroom above noise floor (in dB) that constitutes a clear channel for transmission
#if FULL_RSSI_SAMPLING
#define TX_CCA_HEADROOM                6
#else
// When sampling RSSI sparsely, there is a tendency to overestimate the noise floor, so there is no need for headroom
#define TX_CCA_HEADROOM                0
#endif


// Transmission intervals in seconds
#define MIN_TX_INTERVAL                5
#define MIN_MSG_18_TX_INTERVAL        30
#define MAX_MSG_18_TX_INTERVAL       180

// Default interval for message 24 A&B (static data report) = 6 minutes
#define MSG_24_TX_INTERVAL           360

// The spec calls for Class B transmitters to listen for the first 20 bits of each frame before transmitting.
// It takes the Si4463 a few bits' time to switch from RX to TX, so I arbitrarily picked the 12th bit instead.
#define CCA_SLOT_BIT                  11

/*
 * TX safety (board 12.1: Si4463 U1 drives LDMOS Q1, gate bias from PA8).
 *
 * TX watchdog: a one-shot hardware timer (TIM7) is armed at START_TX with
 * the packet's own air time (bits / 9600 bps) plus TX_WDT_MARGIN_MS. Normal
 * AIS packets are capped at TX_WDT_MAX_SLOTS slots (ITU-R M.1371: at most
 * five consecutive slots); `tx test` packets (9600 bits = 1 s) use their own
 * length. On expiry the PA bias is cut and U1 is put back into RX; if U1 does
 * not answer CTS it is shut down (SDN1 high) and the unit reboots.
 * Reported as $PAIERR,TXWDT,<count>,<0 = recovered | 1 = shutdown + reboot>.
 */
#define TX_WDT_MARGIN_MS              10
#define TX_WDT_MAX_SLOTS               5

/*
 * Bench hook: `tx test wdt` sends a test packet with a TX_WDT_TEST_MS
 * watchdog (shorter than its 1 s air time) to exercise the recovery path;
 * `tx test wdt hard` also simulates an unresponsive U1 (shutdown + reboot).
 * Set to 0 for release builds.
 */
#ifndef TX_WDT_TEST_CMD
#define TX_WDT_TEST_CMD                0
#endif
#define TX_WDT_TEST_MS               100

// `tx test` sends 1 s of carrier; allow one every TX_TEST_MIN_INTERVAL_MS
// (10 s -> at most 10% duty on Q1 / IC1).
#define TX_TEST_MIN_INTERVAL_MS    10000

/*
 * Bench RX test (`rxtest`, 4.6.4). Tunes one Si4463 (U2 by default, or U1 used
 * as a receiver only) to an arbitrary frequency and reports RSSI. All TX is
 * blocked while it runs. The synthesizer band of the AIS config (outdiv 24)
 * is specified for 142-175 MHz; the limits below allow a little margin, the
 * PLL may not lock at the very ends.
 */
#define RXTEST_XO_HZ               30000000UL
#define RXTEST_MIN_HZ             136000000UL
#define RXTEST_MAX_HZ             180000000UL
#define RXTEST_DEFAULT_S                  60
#define RXTEST_MAX_S                     600
#define RXTEST_REPORT_MS                 250    // $PARXT period (point mode)
#define RXTEST_SAMPLE_MS                   2    // RSSI sample period (point mode)
#define RXTEST_SETTLE_MS                   5    // discard after each retune
#define RXTEST_MIN_DWELL_MS               10
#define RXTEST_MAX_DWELL_MS             5000
#define RXTEST_MAX_POINTS               4001

/*
 * Si4463 digital PA ramp-up (PA_MODE.DIG_PWR_SEQ = 1). PA_DIG_PWR_SEQ_CONFIG
 * steps PA_PWR_LVL up from 0 one DDAC step at a time, DIG_PWR_SEQ_DELAY x
 * 0.1 us per step (3..127). The delay is computed per level so the ramp
 * lasts about PA_RAMP_TARGET_US for any pa_level (it is shorter only for
 * levels below ~20, where the 12.7 us maximum delay is reached).
 */
#define PA_RAMP_TARGET_US            250

/*
 * Si446x rev C2A errata 2.12: the falling edge of the digital PA ramp is
 * abrupt. Silicon Labs workaround, applied once to U1 after POWER_UP:
 * SPI write F1 47 4B 00, wait CTS, then SLEEP -> READY.
 * https://www.silabs.com/documents/public/errata/ezradio-ezradiopro-c2a-a2a-errata.pdf
 * Off by default; the PA bias RC ramp-down (PA8) is used either way.
 * Enable with -DSI446X_ERRATA_2_12_RAMPDOWN_FIX=1 and verify the TX envelope.
 */
#ifndef SI446X_ERRATA_2_12_RAMPDOWN_FIX
#define SI446X_ERRATA_2_12_RAMPDOWN_FIX 0
#endif

/*
 * USART1 (host/ESP32/USB) slot-aligned output around own AIS TX.
 *
 * Class B CS may start TX at CCA_SLOT_BIT (11) of any later slot while a
 * packet is assigned. A PRE mute cannot cover that (4.5.7 stalled for
 * minutes; 4.5.8 capped at 90 ms, then TX started mid-sentence).
 *
 * While a packet is eligible, USART1 may only START a sentence after this
 * slot's CCA did not transmit, and only if the sentence finishes before the
 * next bit 11 plus SLOT_MARGIN. One slot = 256 bits @ 9600 (~26.67 ms).
 * An 82-char 8N1 line is ~21.4 ms at 38400, so a free slot carries at least
 * one sentence. No packet pending → free run. TX + POST still hold.
 *
 * 4.5.9 field: max_out_lat_ms 553 with hold_max 374 — an AIVDM burst plus a
 * GNSS 1 Hz dump (~20 long lines) while slot-gated, and a 3 ms margin left
 * only ~2 ms to start an 82-char GSV. Skip WFI while output is pending so
 * the bit-12 window is not missed; close a split hold after OPEN_HOLD_MS.
 */
#define UART_QUIET_POST_TX_MS          8
#define UART_QUIET_MAX_MS             90
#define UART_QUIET_SLOT_MARGIN_MS      2
#define UART_QUIET_OPEN_HOLD_MS       40
#define UART_QUIET_HOLD_BUF          512

/*
 * GNSS UART rate auto-detection (GPS::serviceLink(), non-blocking).
 *
 * Board 11.9.x ships an L76L-M33 at 9600, Board 11.10+ an LC76G at 115200,
 * on the same receive-only USART2. After GNSS power-up the GPS listens at the
 * stored hint (115200 if none) and locks once GNSS_LOCK_VALID_LINES sentences
 * with a valid checksum arrive. Both modules emit checksummed NMEA every
 * second even without a fix, so detection does not wait for a fix.
 *
 * No valid line within the window → next candidate. A wrong rate also shows
 * up as continuous FE/NE, which allows an early switch. Once locked, silence
 * for GNSS_LINK_LOST_MS while enabled re-enters probing at the same rate.
 * Windows exceed one 1 Hz output period so a burst cannot be missed (an L76L
 * burst lasts ~0.6 s at 9600).
 */
#define GNSS_PROBE_BOOT_WINDOW_MS    2500   // first window after power-up / re-probe
#define GNSS_PROBE_WINDOW_MS         1500   // following windows
#define GNSS_PROBE_FAST_MS            300   // earliest early switch
#define GNSS_PROBE_FAST_ERR_EVENTS     16   // FE/NE polls with zero valid lines
#define GNSS_LOCK_VALID_LINES           2
#define GNSS_LINK_LOST_MS            5000
#define GNSS_HINT_IDLE_MS             200   // persist the hint in the gap after a burst


#define BOOTMODE_ADDRESS              0x20009C00
#define DFU_FLAG_MAGIC                0xa191feed
#define CLI_FLAG_MAGIC                0x209a388d

#define OTP_DATA                      1

#define ENABLE_WDT                    1

/**
 * This is a bit of a pain, but in the legacy breakout boards the TX LED
 * was manipulated by both a hardware switch and the GPIO, so the MCU logic is reversed.
 *
 * The only way to support those legacy boards is to build a separate binary
 * with this switch predefined as 1. There is no automated way to detect which kind of breakout MAIANA has.
 */
#ifndef LEGACY_BREAKOUTS
#define LEGACY_BREAKOUTS              1
#endif



#endif /* CONFIG_H_ */
