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

/**
 * @brief Which trouble codes to read: stored (mode 03) or pending (mode 07)
 *
 * Both modes only read. Clearing codes (mode 04) is a write and is not on the allowlist.
 */
enum class DtcKind {
  Stored,
  Pending,
};

/**
 * @brief Outcome of one trouble-code read
 */
struct ObdDtcResult {
  bool ok = false;
  QStringList codes;  // For example "P0133"
  QString reason;     // Reason code, or the adapter's error text. Empty when ok.
  bool linkLost = false;
};

/**
 * @brief Parses the topic payload name: "stored" or "pending"
 * @return false for any other name
 */
bool parseDtcKind(const QString& name, DtcKind* kind);

/**
 * @brief The payload name of a kind, as used in obd/dtc/result
 */
QString dtcKindName(DtcKind kind);

/**
 * @brief Decodes the data lines of a mode 03 or mode 07 reply
 *
 * The reply is a 43 (or 47) byte followed by two-byte codes. Lines are joined, so a reply
 * split over several CAN frames decodes the same. 0000 is padding and is skipped. A reply that
 * does not start with the response byte, has an odd number of bytes, or is not hex is refused.
 */
ObdDtcResult decodeDtcReply(DtcKind kind, const QStringList& lines);
