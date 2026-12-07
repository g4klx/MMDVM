/*
 *   Copyright (C) 2015,2016,2017,2018,2020,2024 by Jonathan Naylor G4KLX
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

#if !defined(DPMRTX_H)
#define  DPMRTX_H

#include "RingBuffer.h"

class CDPMRTX {
public:
  CDPMRTX();

  uint8_t writeHeader(const uint8_t* data, uint16_t length);
  uint8_t writeData(const uint8_t* data, uint16_t length);
  uint8_t writeEOT(const uint8_t* data, uint16_t length);

  void process();

  void setTXDelay(uint8_t delay);

  uint8_t getSpace() const;

  void setParams(uint8_t txHang);

private:
  CRingBuffer<uint8_t>             m_buffer;
  arm_fir_interpolate_instance_q15 m_modFilter;
#if defined(USE_DPMR_TX_SINC)
  arm_fir_instance_q15             m_sincFilter;
#endif
  q15_t                            m_modState[16U];    // blockSize + phaseLength - 1, 4 + 9 - 1 plus some spare
#if defined(USE_DPMR_TX_SINC)
  q15_t                            m_sincState[70U];   // NoTaps + BlockSize - 1, 22 + 40 - 1 plus some spare
#endif
  uint8_t                          m_poBuffer[1200U];
  uint16_t                         m_poLen;
  uint16_t                         m_poPtr;
  uint8_t                          m_flush;
  uint16_t                         m_txDelay;
  uint32_t                         m_txHang;
  uint32_t                         m_txCount;

  void writeByte(uint8_t c);
  void writeSilence();
};

#endif

#endif

