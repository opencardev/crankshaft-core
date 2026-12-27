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

#include "Elm327Link.h"

#include <QElapsedTimer>
#include <QRegularExpression>

#include "../transport/Transport.h"

namespace {

// Read-only AT commands: reset, identification, echo and line-feed settings, voltage and
// protocol description. None of them changes pins, voltages, programmable parameters or
// the protocol. ATZ resets the adapter's settings to their defaults, which is why it is
// on the list: the setup sequence starts with it.
const QStringList kSetupCommands = {
    QStringLiteral("ATZ"),  QStringLiteral("ATI"),  QStringLiteral("ATE0"),
    QStringLiteral("ATE1"), QStringLiteral("ATL0"), QStringLiteral("ATL1"),
    QStringLiteral("ATS0"), QStringLiteral("ATH0"), QStringLiteral("ATRV"),
    QStringLiteral("ATDP"), QStringLiteral("ATDPN"),
};

// Mode 01 request: 01 followed by a two-digit PID, for example 010D or 0142.
const QRegularExpression kPidRequest(QStringLiteral("^01[0-9A-F]{2}$"));

// Trouble-code reads: 03 for stored codes and 07 for pending codes. Both only read. Mode 04
// clears codes, so it is not matched here and stays refused.
const QRegularExpression kDtcRequest(QStringLiteral("^0[37]$"));

// Error replies from the ELM327 datasheet, p.91-93. "NO DATA" is handled separately.
const QStringList kErrorReplies = {
    QStringLiteral("?"),
    QStringLiteral("ACT ALERT"),
    QStringLiteral("BUFFER FULL"),
    QStringLiteral("BUS BUSY"),
    QStringLiteral("BUS ERROR"),
    QStringLiteral("CAN ERROR"),
    QStringLiteral("DATA ERROR"),
    QStringLiteral("<DATA ERROR"),
    QStringLiteral("FB ERROR"),
    QStringLiteral("LP ALERT"),
    QStringLiteral("LV RESET"),
    QStringLiteral("<RX ERROR"),
    QStringLiteral("STOPPED"),
    QStringLiteral("UNABLE TO CONNECT"),
};

// ERRxx, for example ERR94 (a fatal CAN error that blocks CAN searches until ATFE or a
// power cycle, datasheet p.93).
const QRegularExpression kErrCode(QStringLiteral("^ERR[0-9A-F]{2}$"));

// Informational lines that come before a reply. They are not data.
const QString kSearching = QStringLiteral("SEARCHING...");
const QString kNoData = QStringLiteral("NO DATA");

constexpr int kMaxCommandLength = 16;

}  // namespace

Elm327Link::Elm327Link(Transport* transport) : m_transport(transport) {}

QString Elm327Link::normalise(const QString& command) {
  QString result = command.toUpper();
  result.remove(QLatin1Char(' '));
  return result;
}

bool Elm327Link::isAllowed(const QString& normalised) {
  if (normalised.isEmpty() || normalised.size() > kMaxCommandLength) {
    return false;
  }
  if (kSetupCommands.contains(normalised)) {
    return true;
  }
  return kPidRequest.match(normalised).hasMatch() || kDtcRequest.match(normalised).hasMatch();
}

ElmReply Elm327Link::exchange(const QString& command, int timeoutMs) {
  const QString normalised = normalise(command);
  if (!isAllowed(normalised)) {
    return {ElmStatus::Refused, {}, QStringLiteral("command_not_allowed")};
  }
  if (!m_transport || !m_transport->isOpen()) {
    return {ElmStatus::TransportError, {}, QStringLiteral("transport_closed")};
  }

  // Discard bytes left from an earlier command, so they are not read as this reply.
  m_transport->read();
  m_framer.clear();

  const QByteArray wire = normalised.toLatin1() + '\r';
  if (m_transport->write(wire) != wire.size()) {
    return {ElmStatus::TransportError, {}, QStringLiteral("transport_write_failed")};
  }

  QElapsedTimer timer;
  timer.start();
  while (!m_framer.feed(m_transport->read())) {
    const qint64 remaining = timeoutMs - timer.elapsed();
    if (remaining <= 0 || !m_transport->waitForData(static_cast<int>(remaining))) {
      return {ElmStatus::Timeout, {}, QStringLiteral("timeout")};
    }
  }

  return parse(normalised, m_framer.takeReply());
}

ElmReply Elm327Link::parse(const QString& command, const QStringList& raw) {
  ElmReply reply;
  reply.status = ElmStatus::Ok;

  for (const QString& line : raw) {
    // The adapter echoes the command when echo is on (ATE0 turns it off).
    if (line == command || line == kSearching) {
      continue;
    }
    if (line == kNoData) {
      return {ElmStatus::NoData, {}, kNoData};
    }
    if (kErrorReplies.contains(line) || kErrCode.match(line).hasMatch()) {
      return {ElmStatus::AdapterError, {}, line};
    }
    reply.lines.append(line);
  }
  return reply;
}
