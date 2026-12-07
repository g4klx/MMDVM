/*
 *   Copyright (C) 2009-2018,2020,2024 by Jonathan Naylor G4KLX
 *   Copyright (C) 2026 by Andy Taylor MW0MWZ
 *
 *   This program is free software; you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation; either version 2 of the License, or
 *   (at your option) any later version.
 *
 *   This program is distributed in the hope that it will be useful,
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *   GNU General Public License for more details.
 *
 *   You should have received a copy of the GNU General Public License
 *   along with this program; if not, write to the Free Software
 *   Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 */

#include "Config.h"

#if defined(MODE_DPMR)

#include "Globals.h"
#include "DPMRRX.h"
#include "Utils.h"

const q15_t SCALING_FACTOR = 18750;      // Q15(0.55)

const uint8_t MAX_FS1_BIT_START_ERRS = 2U;
const uint8_t MAX_FS2_BIT_START_ERRS = 0U;
const uint8_t MAX_FS2_BIT_RUN_ERRS   = 3U;
const uint8_t MAX_FS3_BIT_RUN_ERRS   = 2U;

const uint8_t MAX_FS1_SYMBOLS_ERRS = 3U;
const uint8_t MAX_FS2_SYMBOLS_ERRS = 2U;
const uint8_t MAX_FS3_SYMBOLS_ERRS = 2U;

const uint8_t BIT_MASK_TABLE[] = {0x80U, 0x40U, 0x20U, 0x10U, 0x08U, 0x04U, 0x02U, 0x01U};

#define WRITE_BIT1(p,i,b) p[(i)>>3] = (b) ? (p[(i)>>3] | BIT_MASK_TABLE[(i)&7]) : (p[(i)>>3] & ~BIT_MASK_TABLE[(i)&7])

const uint8_t NOAVEPTR = 99U;

const uint16_t NOENDPTR = 9999U;

// FS2 is in every other payload frame
const unsigned int MAX_FS2_FRAMES = 7U;

// From the end of a header to the end of the next FS2 or FS3
const uint16_t POST_HEADER_SYNC = DPMR_FS2_LENGTH_SAMPLES;

// A preamble and FS1 plus a margin
const uint16_t POST_HEADER_TIMEOUT = ((DPMR_PREAMBLE_LENGTH_BYTES * 4U) + DPMR_FS1_LENGTH_SYMBOLS) * DPMR_RADIO_SYMBOL_LENGTH + 20U;

CDPMRRX::CDPMRRX() :
m_state(DPMRRXS_NONE),
m_bitBuffer(),
m_buffer(),
m_bitPtr(0U),
m_dataPtr(0U),
m_startPtr(NOENDPTR),
m_endPtr(NOENDPTR),
m_fsPtr(NOENDPTR),
m_minFSPtr(NOENDPTR),
m_maxFSPtr(NOENDPTR),
m_syncType(DPMRSYNC_NONE),
m_maxCorr(0),
m_lostCount(0U),
m_countdown(0U),
m_postCount(0U),
m_fs2Slot(false),
m_frameSync(false),
m_centre(),
m_centreVal(0),
m_threshold(),
m_thresholdVal(0),
m_averagePtr(NOAVEPTR),
m_rssiAccum(0U),
m_rssiCount(0U)
{
}

void CDPMRRX::reset()
{
  m_state        = DPMRRXS_NONE;
  m_dataPtr      = 0U;
  m_bitPtr       = 0U;
  m_maxCorr      = 0;
  m_syncType     = DPMRSYNC_NONE;
  m_averagePtr   = NOAVEPTR;
  m_startPtr     = NOENDPTR;
  m_endPtr       = NOENDPTR;
  m_fsPtr        = NOENDPTR;
  m_minFSPtr     = NOENDPTR;
  m_maxFSPtr     = NOENDPTR;
  m_centreVal    = 0;
  m_thresholdVal = 0;
  m_lostCount    = 0U;
  m_countdown    = 0U;
  m_postCount    = 0U;
  m_fs2Slot      = false;
  m_frameSync    = false;
  m_rssiAccum    = 0U;
  m_rssiCount    = 0U;
}

void CDPMRRX::samples(const q15_t* samples, uint16_t* rssi, uint8_t length)
{
  for (uint8_t i = 0U; i < length; i++) {
    q15_t sample = samples[i];

    m_rssiAccum += rssi[i];
    m_rssiCount++;

    m_bitBuffer[m_bitPtr] <<= 1;
    if (sample < 0)
      m_bitBuffer[m_bitPtr] |= 0x01U;

    m_buffer[m_dataPtr] = sample;

    switch (m_state) {
    case DPMRRXS_HEADER:
      processHeader(sample);
      break;
    case DPMRRXS_POSTHEADER:
      processPostHeader(sample);
      break;
    case DPMRRXS_DATA:
      processData(sample);
      break;
    case DPMRRXS_END:
      processEnd(sample);
      break;
    default:
      processNone(sample);
      break;
    }

    m_dataPtr++;
    if (m_dataPtr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
      m_dataPtr = 0U;

    m_bitPtr++;
    if (m_bitPtr >= DPMR_RADIO_SYMBOL_LENGTH)
      m_bitPtr = 0U;
  }
}

void CDPMRRX::processNone(q15_t sample)
{
  bool fs1 = correlateFS1();
  bool fs2 = correlateFS2();

  if (fs1 || fs2) {
    // On the first sync, start the countdown to the state change
    if (m_countdown == 0U) {
      m_rssiAccum = 0U;
      m_rssiCount = 0U;

      io.setDecode(true);
      io.setADCDetection(true);

      m_countdown = 5U;
    }
  }

  if (m_countdown > 0U)
    m_countdown--;

  if (m_countdown == 1U) {
    m_countdown = 0U;

    if (m_syncType == DPMRSYNC_FS1) {
      m_state = DPMRRXS_HEADER;

      m_endPtr = m_startPtr + DPMR_HEADER_FRAME_LENGTH_SAMPLES - DPMR_RADIO_SYMBOL_LENGTH;
      if (m_endPtr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
        m_endPtr -= DPMR_DATA_FRAME_LENGTH_SAMPLES;
    } else if (m_syncType == DPMRSYNC_FS2) {
      DEBUG4("DPMRRX: late entry on FS2 pos/centre/threshold", m_fsPtr, m_centreVal, m_thresholdVal);

      m_state     = DPMRRXS_DATA;
      m_lostCount = MAX_FS2_FRAMES;
      m_frameSync = true;
      m_fs2Slot   = true;

      m_endPtr = m_startPtr + DPMR_DATA_FRAME_LENGTH_SAMPLES - DPMR_RADIO_SYMBOL_LENGTH;
      if (m_endPtr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
        m_endPtr -= DPMR_DATA_FRAME_LENGTH_SAMPLES;

      m_minFSPtr = m_fsPtr + DPMR_DATA_FRAME_LENGTH_SAMPLES - 1U;
      if (m_minFSPtr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
        m_minFSPtr -= DPMR_DATA_FRAME_LENGTH_SAMPLES;

      m_maxFSPtr = m_fsPtr + 1U;
      if (m_maxFSPtr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
        m_maxFSPtr -= DPMR_DATA_FRAME_LENGTH_SAMPLES;
    }
  }
}

void CDPMRRX::processHeader(q15_t sample)
{
  if (m_dataPtr == m_endPtr) {
    calculateLevels(m_startPtr, DPMR_HEADER_FRAME_LENGTH_SYMBOLS);

    DEBUG4("DPMRRX: FS1 sync found pos/centre/threshold", m_fsPtr, m_centreVal, m_thresholdVal);

    uint8_t frame[DPMR_HEADER_FRAME_LENGTH_BYTES + 3U];
    samplesToBits(m_startPtr, DPMR_HEADER_FRAME_LENGTH_SYMBOLS, frame, 8U, m_centreVal, m_thresholdVal);

    frame[0U] = 0x01U;

    writeRSSIHeader(frame);

    m_state     = DPMRRXS_POSTHEADER;
    m_postCount = 0U;
    m_maxCorr   = 0;
    m_syncType  = DPMRSYNC_NONE;
  }
}

void CDPMRRX::processPostHeader(q15_t sample)
{
  m_postCount++;

  if (m_postCount >= (POST_HEADER_SYNC - 1U) && m_postCount <= (POST_HEADER_SYNC + 1U)) {
    correlateFS2();
    correlateFS3();

    if (m_postCount == (POST_HEADER_SYNC + 1U)) {
      if (m_syncType == DPMRSYNC_FS2) {
        m_state     = DPMRRXS_DATA;
        m_lostCount = MAX_FS2_FRAMES;
        m_frameSync = true;
        m_fs2Slot   = true;

        m_endPtr = m_startPtr + DPMR_DATA_FRAME_LENGTH_SAMPLES - DPMR_RADIO_SYMBOL_LENGTH;
        if (m_endPtr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
          m_endPtr -= DPMR_DATA_FRAME_LENGTH_SAMPLES;

        m_minFSPtr = m_fsPtr + DPMR_DATA_FRAME_LENGTH_SAMPLES - 1U;
        if (m_minFSPtr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
          m_minFSPtr -= DPMR_DATA_FRAME_LENGTH_SAMPLES;

        m_maxFSPtr = m_fsPtr + 1U;
        if (m_maxFSPtr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
          m_maxFSPtr -= DPMR_DATA_FRAME_LENGTH_SAMPLES;
      } else if (m_syncType == DPMRSYNC_FS3) {
        m_state = DPMRRXS_END;

        m_endPtr = m_startPtr + DPMR_END_FRAME_LENGTH_SAMPLES - DPMR_RADIO_SYMBOL_LENGTH;
        if (m_endPtr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
          m_endPtr -= DPMR_DATA_FRAME_LENGTH_SAMPLES;
      } else {
        m_maxCorr  = 0;
        m_syncType = DPMRSYNC_NONE;
      }
    }

    return;
  }

  // A repeated header
  if (m_postCount > (POST_HEADER_SYNC + 1U)) {
    bool ret = correlateFS1();
    if (ret && m_countdown == 0U)
      m_countdown = 5U;

    if (m_countdown > 0U)
      m_countdown--;

    if (m_countdown == 1U) {
      m_countdown = 0U;

      m_state = DPMRRXS_HEADER;

      m_endPtr = m_startPtr + DPMR_HEADER_FRAME_LENGTH_SAMPLES - DPMR_RADIO_SYMBOL_LENGTH;
      if (m_endPtr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
        m_endPtr -= DPMR_DATA_FRAME_LENGTH_SAMPLES;

      return;
    }
  }

  if (m_countdown == 0U && m_postCount > POST_HEADER_TIMEOUT) {
    DEBUG1("DPMRRX: no sync after the header, lost lock");

    io.setDecode(false);
    io.setADCDetection(false);

    serial.writeDPMRLost();

    m_state      = DPMRRXS_NONE;
    m_endPtr     = NOENDPTR;
    m_averagePtr = NOAVEPTR;
    m_countdown  = 0U;
    m_maxCorr    = 0;
    m_syncType   = DPMRSYNC_NONE;
    m_fs2Slot    = false;
    m_frameSync  = false;
  }
}

void CDPMRRX::processData(q15_t sample)
{
  bool inWindow;
  if (m_minFSPtr < m_maxFSPtr)
    inWindow = m_dataPtr >= m_minFSPtr && m_dataPtr <= m_maxFSPtr;
  else
    inWindow = m_dataPtr >= m_minFSPtr || m_dataPtr <= m_maxFSPtr;

  // FS2 and FS3 are only looked for where an FS2 is due
  if (m_fs2Slot && inWindow) {
    correlateFS2();
    correlateFS3();

    if (m_dataPtr == m_maxFSPtr) {
      if (m_syncType == DPMRSYNC_FS3) {
        m_state = DPMRRXS_END;

        m_endPtr = m_startPtr + DPMR_END_FRAME_LENGTH_SAMPLES - DPMR_RADIO_SYMBOL_LENGTH;
        if (m_endPtr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
          m_endPtr -= DPMR_DATA_FRAME_LENGTH_SAMPLES;

        return;
      }

      if (m_syncType == DPMRSYNC_FS2) {
        m_lostCount = MAX_FS2_FRAMES;
        m_frameSync = true;

        m_endPtr = m_startPtr + DPMR_DATA_FRAME_LENGTH_SAMPLES - DPMR_RADIO_SYMBOL_LENGTH;
        if (m_endPtr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
          m_endPtr -= DPMR_DATA_FRAME_LENGTH_SAMPLES;
      }
    }
  }

  if (m_dataPtr == m_endPtr) {
    // Only move the window on a good sync
    if (m_frameSync) {
      m_minFSPtr = m_fsPtr + DPMR_DATA_FRAME_LENGTH_SAMPLES - 1U;
      if (m_minFSPtr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
        m_minFSPtr -= DPMR_DATA_FRAME_LENGTH_SAMPLES;

      m_maxFSPtr = m_fsPtr + 1U;
      if (m_maxFSPtr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
        m_maxFSPtr -= DPMR_DATA_FRAME_LENGTH_SAMPLES;
    }

    calculateLevels(m_startPtr, DPMR_DATA_FRAME_LENGTH_SYMBOLS);

    uint8_t frame[DPMR_DATA_FRAME_LENGTH_BYTES + 3U];
    samplesToBits(m_startPtr, DPMR_DATA_FRAME_LENGTH_SYMBOLS, frame, 8U, m_centreVal, m_thresholdVal);

    // We've not seen a data sync for too long, signal RXLOST and change to RX_NONE
    m_lostCount--;
    if (m_lostCount == 0U) {
      DEBUG1("DPMRRX: FS2 sync timed out, lost lock");

      io.setDecode(false);
      io.setADCDetection(false);

      serial.writeDPMRLost();

      m_state      = DPMRRXS_NONE;
      m_endPtr     = NOENDPTR;
      m_averagePtr = NOAVEPTR;
      m_countdown  = 0U;
      m_maxCorr    = 0;
      m_syncType   = DPMRSYNC_NONE;
      m_fs2Slot    = false;
      m_frameSync  = false;
    } else {
      frame[0U] = m_frameSync ? 0x01U : 0x00U;
      writeRSSIData(frame);

      m_frameSync = false;
      m_fs2Slot   = !m_fs2Slot;
      m_maxCorr   = 0;
      m_syncType  = DPMRSYNC_NONE;
    }
  }
}

void CDPMRRX::processEnd(q15_t sample)
{
  if (m_dataPtr == m_endPtr) {
    DEBUG4("DPMRRX: FS3 sync found pos/centre/threshold", m_fsPtr, m_centreVal, m_thresholdVal);

    uint8_t frame[DPMR_END_FRAME_LENGTH_BYTES + 3U];
    samplesToBits(m_startPtr, DPMR_END_FRAME_LENGTH_SYMBOLS, frame, 8U, m_centreVal, m_thresholdVal);

    frame[0U] = 0x01U;

    writeRSSIEnd(frame);

    io.setDecode(false);
    io.setADCDetection(false);

    m_state      = DPMRRXS_NONE;
    m_endPtr     = NOENDPTR;
    m_averagePtr = NOAVEPTR;
    m_countdown  = 0U;
    m_maxCorr    = 0;
    m_syncType   = DPMRSYNC_NONE;
    m_fs2Slot    = false;
    m_frameSync  = false;
  }
}

bool CDPMRRX::correlateFS1()
{
  if (countBits32((m_bitBuffer[m_bitPtr] & DPMR_FS1_SYMBOLS_MASK) ^ DPMR_FS1_SYMBOLS) <= MAX_FS1_SYMBOLS_ERRS) {
    uint16_t ptr = m_dataPtr + DPMR_DATA_FRAME_LENGTH_SAMPLES - DPMR_FS1_LENGTH_SAMPLES + DPMR_RADIO_SYMBOL_LENGTH;
    if (ptr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
      ptr -= DPMR_DATA_FRAME_LENGTH_SAMPLES;

    q31_t corr = 0;
    q15_t min =  16000;
    q15_t max = -16000;

    for (uint8_t i = 0U; i < DPMR_FS1_LENGTH_SYMBOLS; i++) {
      q15_t val = m_buffer[ptr];

      if (val > max)
        max = val;
      if (val < min)
        min = val;

      switch (DPMR_FS1_SYMBOLS_VALUES[i]) {
      case +3:
        corr -= (val + val + val);
        break;
      case +1:
        corr -= val;
        break;
      case -1:
        corr += val;
        break;
      default:  // -3
        corr += (val + val + val);
        break;
      }

      ptr += DPMR_RADIO_SYMBOL_LENGTH;
      if (ptr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
        ptr -= DPMR_DATA_FRAME_LENGTH_SAMPLES;
    }

    if (corr > m_maxCorr) {
      q15_t centre    = m_centreVal;
      q15_t threshold = m_thresholdVal;

      if (m_averagePtr == NOAVEPTR) {
        centre = (max + min) >> 1;

        q31_t v1 = (max - centre) * SCALING_FACTOR;
        threshold = q15_t(v1 >> 15);
      }

      uint16_t startPtr = m_dataPtr + DPMR_DATA_FRAME_LENGTH_SAMPLES - DPMR_FS1_LENGTH_SAMPLES + DPMR_RADIO_SYMBOL_LENGTH;
      if (startPtr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
        startPtr -= DPMR_DATA_FRAME_LENGTH_SAMPLES;

      uint8_t sync[DPMR_FS1_BYTES_LENGTH];
      samplesToBits(startPtr, DPMR_FS1_LENGTH_SYMBOLS, sync, 0U, centre, threshold);

      uint8_t errs = 0U;
      for (uint8_t i = 0U; i < DPMR_FS1_BYTES_LENGTH; i++)
        errs += countBits8(sync[i] ^ DPMR_FS1_BYTES[i]);

      if (errs <= MAX_FS1_BIT_START_ERRS) {
        m_maxCorr      = corr;
        m_syncType     = DPMRSYNC_FS1;
        m_fsPtr        = m_dataPtr;
        m_startPtr     = startPtr;
        m_centreVal    = centre;
        m_thresholdVal = threshold;

        return true;
      }
    }
  }

  return false;
}

bool CDPMRRX::correlateFS2()
{
  if (countBits32((m_bitBuffer[m_bitPtr] & DPMR_FS2_SYMBOLS_MASK) ^ DPMR_FS2_SYMBOLS) <= MAX_FS2_SYMBOLS_ERRS) {
    uint16_t ptr = m_dataPtr + DPMR_DATA_FRAME_LENGTH_SAMPLES - DPMR_FS2_LENGTH_SAMPLES + DPMR_RADIO_SYMBOL_LENGTH;
    if (ptr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
      ptr -= DPMR_DATA_FRAME_LENGTH_SAMPLES;

    q31_t corr = 0;
    q15_t min =  16000;
    q15_t max = -16000;

    for (uint8_t i = 0U; i < DPMR_FS2_LENGTH_SYMBOLS; i++) {
      q15_t val = m_buffer[ptr];

      if (val > max)
        max = val;
      if (val < min)
        min = val;

      switch (DPMR_FS2_SYMBOLS_VALUES[i]) {
      case +3:
        corr -= (val + val + val);
        break;
      case +1:
        corr -= val;
        break;
      case -1:
        corr += val;
        break;
      default:  // -3
        corr += (val + val + val);
        break;
      }

      ptr += DPMR_RADIO_SYMBOL_LENGTH;
      if (ptr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
        ptr -= DPMR_DATA_FRAME_LENGTH_SAMPLES;
    }

    if (corr > m_maxCorr) {
      q15_t centre    = m_centreVal;
      q15_t threshold = m_thresholdVal;

      if (m_averagePtr == NOAVEPTR) {
        centre = (max + min) >> 1;

        q31_t v1 = (max - centre) * SCALING_FACTOR;
        threshold = q15_t(v1 >> 15);
      }

      uint16_t startPtr = m_dataPtr + DPMR_DATA_FRAME_LENGTH_SAMPLES - DPMR_FS2_LENGTH_SAMPLES + DPMR_RADIO_SYMBOL_LENGTH;
      if (startPtr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
        startPtr -= DPMR_DATA_FRAME_LENGTH_SAMPLES;

      uint8_t sync[DPMR_FS2_BYTES_LENGTH];
      samplesToBits(startPtr, DPMR_FS2_LENGTH_SYMBOLS, sync, 0U, centre, threshold);

      uint8_t maxErrs;
      if (m_state == DPMRRXS_NONE)
        maxErrs = MAX_FS2_BIT_START_ERRS;
      else
        maxErrs = MAX_FS2_BIT_RUN_ERRS;

      uint8_t errs = 0U;
      for (uint8_t i = 0U; i < DPMR_FS2_BYTES_LENGTH; i++)
        errs += countBits8(sync[i] ^ DPMR_FS2_BYTES[i]);

      if (errs <= maxErrs) {
        m_maxCorr      = corr;
        m_syncType     = DPMRSYNC_FS2;
        m_fsPtr        = m_dataPtr;
        m_startPtr     = startPtr;
        m_centreVal    = centre;
        m_thresholdVal = threshold;

        return true;
      }
    }
  }

  return false;
}

bool CDPMRRX::correlateFS3()
{
  if (countBits32((m_bitBuffer[m_bitPtr] & DPMR_FS3_SYMBOLS_MASK) ^ DPMR_FS3_SYMBOLS) <= MAX_FS3_SYMBOLS_ERRS) {
    uint16_t ptr = m_dataPtr + DPMR_DATA_FRAME_LENGTH_SAMPLES - DPMR_FS3_LENGTH_SAMPLES + DPMR_RADIO_SYMBOL_LENGTH;
    if (ptr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
      ptr -= DPMR_DATA_FRAME_LENGTH_SAMPLES;

    q31_t corr = 0;
    q15_t min =  16000;
    q15_t max = -16000;

    for (uint8_t i = 0U; i < DPMR_FS3_LENGTH_SYMBOLS; i++) {
      q15_t val = m_buffer[ptr];

      if (val > max)
        max = val;
      if (val < min)
        min = val;

      switch (DPMR_FS3_SYMBOLS_VALUES[i]) {
      case +3:
        corr -= (val + val + val);
        break;
      case +1:
        corr -= val;
        break;
      case -1:
        corr += val;
        break;
      default:  // -3
        corr += (val + val + val);
        break;
      }

      ptr += DPMR_RADIO_SYMBOL_LENGTH;
      if (ptr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
        ptr -= DPMR_DATA_FRAME_LENGTH_SAMPLES;
    }

    if (corr > m_maxCorr) {
      q15_t centre    = m_centreVal;
      q15_t threshold = m_thresholdVal;

      if (m_averagePtr == NOAVEPTR) {
        centre = (max + min) >> 1;

        q31_t v1 = (max - centre) * SCALING_FACTOR;
        threshold = q15_t(v1 >> 15);
      }

      uint16_t startPtr = m_dataPtr + DPMR_DATA_FRAME_LENGTH_SAMPLES - DPMR_FS3_LENGTH_SAMPLES + DPMR_RADIO_SYMBOL_LENGTH;
      if (startPtr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
        startPtr -= DPMR_DATA_FRAME_LENGTH_SAMPLES;

      uint8_t sync[DPMR_FS3_BYTES_LENGTH];
      samplesToBits(startPtr, DPMR_FS3_LENGTH_SYMBOLS, sync, 0U, centre, threshold);

      uint8_t errs = 0U;
      for (uint8_t i = 0U; i < DPMR_FS3_BYTES_LENGTH; i++)
        errs += countBits8(sync[i] ^ DPMR_FS3_BYTES[i]);

      if (errs <= MAX_FS3_BIT_RUN_ERRS) {
        m_maxCorr      = corr;
        m_syncType     = DPMRSYNC_FS3;
        m_fsPtr        = m_dataPtr;
        m_startPtr     = startPtr;
        m_centreVal    = centre;
        m_thresholdVal = threshold;

        return true;
      }
    }
  }

  return false;
}

void CDPMRRX::calculateLevels(uint16_t start, uint16_t count)
{
  q15_t maxPos = -16000;
  q15_t minPos =  16000;
  q15_t maxNeg =  16000;
  q15_t minNeg = -16000;

  for (uint16_t i = 0U; i < count; i++) {
    q15_t sample = m_buffer[start];

    if (sample > 0) {
      if (sample > maxPos)
        maxPos = sample;
      if (sample < minPos)
        minPos = sample;
    } else {
      if (sample < maxNeg)
        maxNeg = sample;
      if (sample > minNeg)
        minNeg = sample;
    }

    start += DPMR_RADIO_SYMBOL_LENGTH;
    if (start >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
      start -= DPMR_DATA_FRAME_LENGTH_SAMPLES;
  }

  q15_t posThresh = (maxPos + minPos) >> 1;
  q15_t negThresh = (maxNeg + minNeg) >> 1;

  q15_t centre = (posThresh + negThresh) >> 1;

  q15_t threshold = posThresh - centre;

  DEBUG5("DPMRRX: pos/neg/centre/threshold", posThresh, negThresh, centre, threshold);

  if (m_averagePtr == NOAVEPTR) {
    for (uint8_t i = 0U; i < 16U; i++) {
      m_centre[i] = centre;
      m_threshold[i] = threshold;
    }

    m_averagePtr = 0U;
  } else {
    m_centre[m_averagePtr] = centre;
    m_threshold[m_averagePtr] = threshold;

    m_averagePtr++;
    if (m_averagePtr >= 16U)
      m_averagePtr = 0U;
  }

  q31_t centreSum    = 0;
  q31_t thresholdSum = 0;

  for (uint8_t i = 0U; i < 16U; i++) {
    centreSum    += m_centre[i];
    thresholdSum += m_threshold[i];
  }

  m_centreVal    = q15_t(centreSum >> 4);
  m_thresholdVal = q15_t(thresholdSum >> 4);
}

void CDPMRRX::samplesToBits(uint16_t start, uint16_t count, uint8_t* buffer, uint16_t offset, q15_t centre, q15_t threshold)
{
  for (uint16_t i = 0U; i < count; i++) {
    q15_t sample = m_buffer[start] - centre;

    if (sample < -threshold) {
      WRITE_BIT1(buffer, offset, false);
      offset++;
      WRITE_BIT1(buffer, offset, true);
      offset++;
    } else if (sample < 0) {
      WRITE_BIT1(buffer, offset, false);
      offset++;
      WRITE_BIT1(buffer, offset, false);
      offset++;
    } else if (sample < threshold) {
      WRITE_BIT1(buffer, offset, true);
      offset++;
      WRITE_BIT1(buffer, offset, false);
      offset++;
    } else {
      WRITE_BIT1(buffer, offset, true);
      offset++;
      WRITE_BIT1(buffer, offset, true);
      offset++;
    }

    start += DPMR_RADIO_SYMBOL_LENGTH;
    if (start >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
      start -= DPMR_DATA_FRAME_LENGTH_SAMPLES;
  }
}

void CDPMRRX::writeRSSIHeader(uint8_t* data)
{
#if defined(SEND_RSSI_DATA)
  if (m_rssiCount > 0U) {
    uint16_t rssi = m_rssiAccum / m_rssiCount;

    data[DPMR_HEADER_FRAME_LENGTH_BYTES + 1U] = (rssi >> 8) & 0xFFU;
    data[DPMR_HEADER_FRAME_LENGTH_BYTES + 2U] = (rssi >> 0) & 0xFFU;

    serial.writeDPMRHeader(data, DPMR_HEADER_FRAME_LENGTH_BYTES + 3U);
  } else {
    serial.writeDPMRHeader(data, DPMR_HEADER_FRAME_LENGTH_BYTES + 1U);
  }
#else
  serial.writeDPMRHeader(data, DPMR_HEADER_FRAME_LENGTH_BYTES + 1U);
#endif

  m_rssiAccum = 0U;
  m_rssiCount = 0U;
}

void CDPMRRX::writeRSSIData(uint8_t* data)
{
#if defined(SEND_RSSI_DATA)
  if (m_rssiCount > 0U) {
    uint16_t rssi = m_rssiAccum / m_rssiCount;

    data[DPMR_DATA_FRAME_LENGTH_BYTES + 1U] = (rssi >> 8) & 0xFFU;
    data[DPMR_DATA_FRAME_LENGTH_BYTES + 2U] = (rssi >> 0) & 0xFFU;

    serial.writeDPMRData(data, DPMR_DATA_FRAME_LENGTH_BYTES + 3U);
  } else {
    serial.writeDPMRData(data, DPMR_DATA_FRAME_LENGTH_BYTES + 1U);
  }
#else
  serial.writeDPMRData(data, DPMR_DATA_FRAME_LENGTH_BYTES + 1U);
#endif

  m_rssiAccum = 0U;
  m_rssiCount = 0U;
}

void CDPMRRX::writeRSSIEnd(uint8_t* data)
{
#if defined(SEND_RSSI_DATA)
  if (m_rssiCount > 0U) {
    uint16_t rssi = m_rssiAccum / m_rssiCount;

    data[DPMR_END_FRAME_LENGTH_BYTES + 1U] = (rssi >> 8) & 0xFFU;
    data[DPMR_END_FRAME_LENGTH_BYTES + 2U] = (rssi >> 0) & 0xFFU;

    serial.writeDPMREOT(data, DPMR_END_FRAME_LENGTH_BYTES + 3U);
  } else {
    serial.writeDPMREOT(data, DPMR_END_FRAME_LENGTH_BYTES + 1U);
  }
#else
  serial.writeDPMREOT(data, DPMR_END_FRAME_LENGTH_BYTES + 1U);
#endif

  m_rssiAccum = 0U;
  m_rssiCount = 0U;
}

#endif

