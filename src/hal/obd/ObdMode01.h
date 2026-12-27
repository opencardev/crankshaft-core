/*
 * Project: Crankshaft
 * This file is part of Crankshaft project.
 * Copyright (C) 2025 OpenCarDev Team
 *
 *  Crankshaft is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  Crankshaft is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with Crankshaft. If not, see <http://www.gnu.org/licenses/>.
 */

#pragma once

#include <QList>
#include <QString>

#include "ObdDtc.h"

class Elm327Link;

// The mode 01 PIDs the first OBD spike reads (ADR-0007, "Scope of the first spike").
constexpr quint8 kPidVehicleSpeed = 0x0D;          // km/h, one byte
constexpr quint8 kPidControlModuleVoltage = 0x42;  // volts, ((A * 256) + B) / 1000

/**
 * @brief Static facts about one supported PID
 */
struct ObdPidInfo {
  quint8 pid;
  QString name;  // Topic payload name, for example "vehicle_speed"
  QString unit;
  int dataBytes;  // Bytes after the 41 and PID bytes
};

/**
 * @brief Looks up a supported PID
 * @return The PID's info, or nullptr if the spike does not read it
 */
const ObdPidInfo* obdPidInfo(quint8 pid);

/**
 * @brief The PIDs the spike polls, in poll order
 */
QList<quint8> obdSpikePids();

/**
 * @brief Adapter setup from the adapter profile's init block
 */
struct ObdInitOptions {
  bool echo = false;      // ATE1 when true, ATE0 otherwise
  bool linefeeds = false;  // ATL1 when true, ATL0 otherwise
  int timeoutMs = 1000;    // Timeout for each PID request
};

/**
 * @brief Outcome of one step: a setup sequence or one command
 */
struct ObdCommandStatus {
  bool ok = false;
  bool linkLost = false;  // The transport closed or a write failed. Worth a reconnect.
  QString reason;         // Reason code, or the adapter's error text. Empty when ok.
};

/**
 * @brief One decoded PID value, or the reason it could not be read
 */
struct ObdPidValue {
  bool ok = false;
  double value = 0.0;
  QString reason;  // Reason code, or the adapter's error text. Empty when ok.
  bool linkLost = false;
};

/**
 * @brief Decodes one mode 01 reply line, for example "410D3C" with spaces off (ATS0)
 *
 * The line must start with 41 and the requested PID. A short line, a line for another PID,
 * or a line that is not hex is refused with a reason code. Extra trailing bytes are ignored.
 */
ObdPidValue decodeMode01Reply(quint8 pid, const QString& line);

/**
 * @brief Reads mode 01 PIDs through an ELM327 link
 *
 * The reader only sends the setup AT commands and mode 01 requests. Both pass the link's
 * allowlist, so the reader cannot send anything else. A PID that is not in the spike's list
 * is refused before any byte is sent.
 */
class ObdPidReader {
 public:
  explicit ObdPidReader(Elm327Link& link, ObdInitOptions init = {});

  /**
   * @brief Sends the setup sequence: ATZ, ATE, ATL, ATS0, ATH0
   * @return The first failure, or ok. Stops at the first command that fails.
   */
  ObdCommandStatus initialise();

  /**
   * @brief Requests one PID and decodes the reply
   */
  ObdPidValue read(quint8 pid);

  /**
   * @brief Reads stored (03) or pending (07) trouble codes
   *
   * NO DATA is a successful read with no codes. A lost link is reported with linkLost set.
   */
  ObdDtcResult readDtcs(DtcKind kind);

 private:
  Elm327Link& m_link;
  ObdInitOptions m_init;
};
