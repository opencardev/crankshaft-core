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

#include <QString>
#include <QStringList>

#include "Elm327Framer.h"

class Transport;

/**
 * @brief Outcome of one command exchange with an ELM327-compatible adapter
 */
enum class ElmStatus {
  Ok,             // The adapter answered with data or OK.
  NoData,         // The adapter answered NO DATA: nothing on the bus replied.
  AdapterError,   // The adapter reported an error (?, CAN ERROR, ERR94, ...).
  Timeout,        // No prompt arrived before the deadline.
  Refused,        // The command is not on the read-only allowlist. Nothing was sent.
  TransportError  // The transport is closed or the write failed. Nothing was sent.
};

struct ElmReply {
  ElmStatus status = ElmStatus::Timeout;
  QStringList lines;  // Data lines only: no command echo, no SEARCHING... noise.
  QString reason;     // Reason code, or the adapter's own error text. Empty on Ok.
};

/**
 * @brief ELM327 text link over any Transport
 *
 * The link is transport-agnostic: USB serial, Bluetooth SPP, BLE and WiFi TCP adapters
 * all speak the same text protocol once the bytes arrive. The adapter does the OBD
 * protocol work. This class only sends a command, collects the reply up to the prompt,
 * and classifies the adapter's error replies.
 *
 * Every command is checked against the read-only allowlist before any byte is written.
 * exchange() is the only path that writes, so no caller can skip the check.
 *
 * Limitation: if a command times out, its late reply can still arrive. The next
 * exchange() drains bytes that are already buffered, but not ones that arrive later.
 */
class Elm327Link {
 public:
  explicit Elm327Link(Transport* transport);

  /**
   * @brief Upper-cases the command and removes spaces, so "01 0d" and "010D" match
   */
  static QString normalise(const QString& command);

  /**
   * @brief True if the normalised command is on the read-only allowlist
   *
   * Allowed: a fixed set of setup and identification AT commands, mode 01 PID requests
   * (01 followed by two hex digits), and the trouble-code reads 03 and 07. Everything else
   * is refused, including mode 04 (clear codes), programmable-parameter, protocol, header,
   * pin and mode-switch commands.
   */
  static bool isAllowed(const QString& normalised);

  /**
   * @brief Sends one command and waits for its reply
   * @param command Command text, for example "ATZ" or "010D"
   * @param timeoutMs Total time to wait for the prompt
   */
  ElmReply exchange(const QString& command, int timeoutMs);

 private:
  static ElmReply parse(const QString& command, const QStringList& raw);

  Transport* m_transport;
  Elm327Framer m_framer;
};
