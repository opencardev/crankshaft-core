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

#include "ObdDtc.h"

#include <QByteArray>
#include <QRegularExpression>

namespace {

constexpr quint8 kStoredResponse = 0x43;
constexpr quint8 kPendingResponse = 0x47;

const QRegularExpression kHexBytes(QStringLiteral("^([0-9A-F]{2})*$"));

ObdDtcResult refused(const QString& reason) {
  return {false, {}, reason, false};
}

// Two bytes make one code. The top two bits of the first byte select the system (P, C, B or
// U), the next two bits are the first digit, and the low nibble is the second digit. The
// second byte is the last two digits.
QString dtcCode(quint8 first, quint8 second) {
  static const char kSystems[] = {'P', 'C', 'B', 'U'};
  QString code;
  code += QLatin1Char(kSystems[(first >> 6) & 0x03]);
  code += QString::number((first >> 4) & 0x03);
  code += QString::number(first & 0x0F, 16).toUpper();
  code += QStringLiteral("%1").arg(static_cast<int>(second), 2, 16, QLatin1Char('0')).toUpper();
  return code;
}

}  // namespace

bool parseDtcKind(const QString& name, DtcKind* kind) {
  if (name == QLatin1String("stored")) {
    *kind = DtcKind::Stored;
    return true;
  }
  if (name == QLatin1String("pending")) {
    *kind = DtcKind::Pending;
    return true;
  }
  return false;
}

QString dtcKindName(DtcKind kind) {
  return kind == DtcKind::Stored ? QStringLiteral("stored") : QStringLiteral("pending");
}

ObdDtcResult decodeDtcReply(DtcKind kind, const QStringList& lines) {
  QByteArray bytes;
  for (const QString& line : lines) {
    QString hex = line;
    hex.remove(QLatin1Char(' '));
    hex = hex.toUpper();
    if (!kHexBytes.match(hex).hasMatch()) {
      return refused(QStringLiteral("malformed_reply"));
    }
    bytes.append(QByteArray::fromHex(hex.toLatin1()));
  }

  const quint8 response = kind == DtcKind::Stored ? kStoredResponse : kPendingResponse;
  if (bytes.isEmpty() || static_cast<quint8>(bytes[0]) != response) {
    return refused(QStringLiteral("not_a_dtc_reply"));
  }
  bytes.remove(0, 1);
  if (bytes.size() % 2 != 0) {
    return refused(QStringLiteral("malformed_reply"));
  }

  ObdDtcResult result{true, {}, QString(), false};
  for (int i = 0; i < bytes.size(); i += 2) {
    const auto first = static_cast<quint8>(bytes[i]);
    const auto second = static_cast<quint8>(bytes[i + 1]);
    if (first == 0 && second == 0) {
      continue;  // Padding, not a code
    }
    result.codes.append(dtcCode(first, second));
  }
  return result;
}
