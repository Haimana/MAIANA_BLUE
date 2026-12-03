/*
  MAIANA Blue firmware (4.6.4): bench RX test (`rxtest`).

  Tunes one Si4463 to an arbitrary frequency (FREQ_CONTROL base, EZ channel 0)
  and reports its RSSI. U2 (receiver, "rx") by default; U1 ("tx") can be used
  as a receiver only. While a test runs:
    - every TX path is blocked (gTXInhibit), pending TX packets are dropped,
    - the chip under test is detached from the bit-clock / slot interrupts
      (normal AIS RX on it is suspended; the other chip keeps receiving),
    - a timeout always ends it.
  On stop / timeout / end of sweep the original FREQ_CONTROL bytes and the
  AIS channel are written back and normal RX resumes.

  Output (NMEA style, checksummed):
    $PARXI,ON,<rx|tx>,POINT,<freq_hz>,<timeout_s>
    $PARXI,ON,<rx|tx>,SWEEP,<start_hz>,<stop_hz>,<step_hz>,<dwell_ms>,<points>
    $PARXI,TUNE,<rx|tx>,<freq_hz>,<timeout_s>
    $PARXI,OFF,<STOP|TIMEOUT|DONE|ERR>
    $PARXI,IDLE | $PARXI,ACTIVE,<rx|tx>,<POINT|SWEEP>,<freq_hz>,<remaining_s>
    $PARXT,<freq_hz>,<rssi_raw>,<rssi_dbm>,<avg_dbm>,<n>,<min_dbm>,<max_dbm>,<rx|tx>
    $PARXS,<idx>,<freq_hz>,<min_raw>,<avg_raw>,<max_raw>,<min_dbm>,<avg_dbm>,<max_dbm>,<n>
  dBm = raw/2 - MODEM_RSSI_COMP - 70 (Si4463 data sheet; COMP read from the chip, 0x40).
*/

#ifndef RXTEST_HPP_
#define RXTEST_HPP_

#include <stdint.h>
#include "AISChannels.h"

class Receiver;

// Bit-clock IC id (1 = U1 transceiver, 2 = U2 receiver) detached by rxtest, 0 = none
extern volatile uint8_t gRXTestIC;

class RXTest
{
public:
  static RXTest &instance();

  void command(const char *args);     // text after "rxtest"
  void poll();                        // main loop
  bool active() const { return mMode != IDLE; }

private:
  enum Mode { IDLE, POINT, SWEEP };

  RXTest();
  bool begin(uint8_t ic);
  bool tune(uint32_t hz);
  void sample();
  void finish(const char *reason);
  void reportPoint();
  void reportSweep();
  void resetStats();
  void emit(char *line);
  const char *chipName() const { return mIC == 1 ? "tx" : "rx"; }

  Mode      mMode;
  uint8_t   mIC;
  Receiver *mChip;
  uint8_t   mSavedFreq[4];
  VHFChannel mSavedCh;
  VHFChannel mSavedNext;
  uint8_t   mOutdiv;
  uint8_t   mPresc;
  int16_t   mOffsetX10;         // (MODEM_RSSI_COMP + 70) * 10

  uint32_t  mFreq;
  uint32_t  mTuneTick;
  uint32_t  mDeadline;
  uint32_t  mTimeoutS;
  uint32_t  mLastSample;
  uint32_t  mLastReport;

  uint32_t  mN;
  uint32_t  mSum;
  uint8_t   mMin;
  uint8_t   mMax;
  uint8_t   mLast;

  uint32_t  mStart;
  uint32_t  mStop;
  uint32_t  mStep;
  uint32_t  mDwell;
  uint32_t  mIdx;
  uint32_t  mPoints;
};

#endif /* RXTEST_HPP_ */
