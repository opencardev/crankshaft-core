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

#include "ObdMode01.h"

#include <algorithm>
#include <iterator>

#include <QRegularExpression>

#include "Elm327Link.h"

namespace {

constexpr quint8 kMode01Reply = 0x41;
constexpr int kResetTimeoutMs = 2000;

const ObdPidInfo kSpecs[] = {
    {kPidVehicleSpeed, QStringLiteral("vehicle_speed"), QStringLiteral("km/h"), 1},
    {kPidControlModuleVoltage, QStringLiteral("control_module_voltage"), QStringLiteral("V"), 2},
};

ObdPidValue failed(const QString& reason) {
  return {false, 0.0, reason};
}

// Converts a reply line to bytes. Spaces are removed first, in case the adapter still sends
// them. Returns an empty array if the line holds anything other than hex digits.
QByteArray bytesOf(const QString& line) {
  QString hex = line;
  hex.remove(QLatin1Char(' '));
  static const QRegularExpression kHex(QStringLiteral("^([0-9A-F]{2})*$"));
  if (!kHex.match(hex.toUpper()).hasMatch()) {
    return {};
  }
  return QByteArray::fromHex(hex.toLatin1());
}

}  // namespace

const ObdPidInfo* obdPidInfo(quint8 pid) {
  const auto info = std::find_if(std::begin(kSpecs), std::end(kSpecs),
                                 [pid](const ObdPidInfo& candidate) { return candidate.pid == pid; });
  return info == std::end(kSpecs) ? nullptr : info;
}

QList<quint8> obdSpikePids() {
  QList<quint8> pids;
  for (const ObdPidInfo& info : kSpecs) {
    pids.append(info.pid);
  }
  return pids;
}

ObdPidValue decodeMode01Reply(quint8 pid, const QString& line) {
  const ObdPidInfo* info = obdPidInfo(pid);
  if (!info) {
    return failed(QStringLiteral("unsupported_pid"));
  }

  const QByteArray bytes = bytesOf(line);
  if (bytes.isEmpty()) {
    return failed(QStringLiteral("malformed_reply"));
  }
  if (bytes.size() < 2 + info->dataBytes) {
    return failed(QStringLiteral("short_reply"));
  }
  if (static_cast<quint8>(bytes[0]) != kMode01Reply || static_cast<quint8>(bytes[1]) != pid) {
    return failed(QStringLiteral("not_this_pid"));
  }

  const auto a = static_cast<quint8>(bytes[2]);
  if (pid == kPidControlModuleVoltage) {
    const auto b = static_cast<quint8>(bytes[3]);
    return {true, ((a * 256) + b) / 1000.0, QString()};
  }
  return {true, static_cast<double>(a), QString()};
}

ObdPidReader::ObdPidReader(Elm327Link& link, ObdInitOptions init) : m_link(link), m_init(init) {}

ObdCommandStatus ObdPidReader::initialise() {
  const QStringList setup = {
      QStringLiteral("ATZ"),
      m_init.echo ? QStringLiteral("ATE1") : QStringLiteral("ATE0"),
      m_init.linefeeds ? QStringLiteral("ATL1") : QStringLiteral("ATL0"),
      QStringLiteral("ATS0"),
      QStringLiteral("ATH0"),
  };
  for (const QString& command : setup) {
    const int timeout = command == QLatin1String("ATZ") ? kResetTimeoutMs : m_init.timeoutMs;
    const ElmReply reply = m_link.exchange(command, timeout);
    if (reply.status != ElmStatus::Ok) {
      return {false, reply.status == ElmStatus::TransportError, reply.reason};
    }
  }
  return {true, false, QString()};
}

ObdPidValue ObdPidReader::read(quint8 pid) {
  // Validate before any byte is sent.
  if (!obdPidInfo(pid)) {
    return failed(QStringLiteral("unsupported_pid"));
  }

  const QString command =
      QStringLiteral("01%1").arg(static_cast<int>(pid), 2, 16, QLatin1Char('0')).toUpper();
  const ElmReply reply = m_link.exchange(command, m_init.timeoutMs);
  if (reply.status != ElmStatus::Ok) {
    ObdPidValue value = failed(reply.reason);
    value.linkLost = reply.status == ElmStatus::TransportError;
    return value;
  }

  for (const QString& line : reply.lines) {
    const ObdPidValue value = decodeMode01Reply(pid, line);
    if (value.ok) {
      return value;
    }
  }
  return failed(QStringLiteral("no_matching_reply"));
}

ObdDtcResult ObdPidReader::readDtcs(DtcKind kind) {
  const QString command = kind == DtcKind::Stored ? QStringLiteral("03") : QStringLiteral("07");
  const ElmReply reply = m_link.exchange(command, m_init.timeoutMs);
  if (reply.status == ElmStatus::NoData) {
    return {true, {}, QString(), false};
  }
  if (reply.status != ElmStatus::Ok) {
    // An empty reason would read as success, so a failure always carries one.
    const QString reason = reply.reason.isEmpty() ? QStringLiteral("no_reply") : reply.reason;
    return {false, {}, reason, reply.status == ElmStatus::TransportError};
  }
  return decodeDtcReply(kind, reply.lines);
}
