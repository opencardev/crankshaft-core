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

#include <gtest/gtest.h>

#include <QByteArray>
#include <QString>
#include <QStringList>

#include "../hal/obd/Elm327Link.h"
#include "../hal/obd/ObdDtc.h"
#include "../hal/obd/ObdMode01.h"
#include "TestSupport.h"

// Decoding

TEST(ObdDtcDecodeTest, OneStoredCodeIsDecoded) {
  const ObdDtcResult result = decodeDtcReply(DtcKind::Stored, {QStringLiteral("43 01 33")});
  EXPECT_TRUE(result.ok);
  EXPECT_EQ(result.codes, QStringList({QStringLiteral("P0133")}));
}

TEST(ObdDtcDecodeTest, TheTopTwoBitsSelectTheSystem) {
  const ObdDtcResult result = decodeDtcReply(
      DtcKind::Stored, {QStringLiteral("43 41 33 81 33 C1 33")});
  EXPECT_TRUE(result.ok);
  EXPECT_EQ(result.codes, QStringList({QStringLiteral("C0133"), QStringLiteral("B0133"),
                                       QStringLiteral("U0133")}));
}

TEST(ObdDtcDecodeTest, HexDigitsAreUpperCase) {
  const ObdDtcResult result = decodeDtcReply(DtcKind::Stored, {QStringLiteral("43 1A 2B")});
  EXPECT_TRUE(result.ok);
  EXPECT_EQ(result.codes, QStringList({QStringLiteral("P1A2B")}));
}

TEST(ObdDtcDecodeTest, PaddingIsSkipped) {
  const ObdDtcResult result =
      decodeDtcReply(DtcKind::Stored, {QStringLiteral("43 01 33 00 00")});
  EXPECT_TRUE(result.ok);
  EXPECT_EQ(result.codes, QStringList({QStringLiteral("P0133")}));
}

TEST(ObdDtcDecodeTest, ALinesSplitOverFramesDecodeTheSameWay) {
  const ObdDtcResult result =
      decodeDtcReply(DtcKind::Stored, {QStringLiteral("43 01"), QStringLiteral("33 02 33")});
  EXPECT_TRUE(result.ok);
  EXPECT_EQ(result.codes, QStringList({QStringLiteral("P0133"), QStringLiteral("P0233")}));
}

TEST(ObdDtcDecodeTest, ThePendingResponseByteIsRequiredForModeSeven) {
  const ObdDtcResult pending = decodeDtcReply(DtcKind::Pending, {QStringLiteral("47 01 33")});
  EXPECT_TRUE(pending.ok);
  EXPECT_EQ(pending.codes, QStringList({QStringLiteral("P0133")}));

  const ObdDtcResult wrongMode = decodeDtcReply(DtcKind::Stored, {QStringLiteral("47 01 33")});
  EXPECT_FALSE(wrongMode.ok);
  EXPECT_EQ(wrongMode.reason, QStringLiteral("not_a_dtc_reply"));
}

TEST(ObdDtcDecodeTest, ANoCodeReplyIsAnEmptySuccess) {
  const ObdDtcResult result = decodeDtcReply(DtcKind::Stored, {QStringLiteral("43 00 00")});
  EXPECT_TRUE(result.ok);
  EXPECT_TRUE(result.codes.isEmpty());
}

TEST(ObdDtcDecodeTest, OtherRepliesAreRefused) {
  EXPECT_EQ(decodeDtcReply(DtcKind::Stored, {QStringLiteral("41 0D 3C")}).reason,
            QStringLiteral("not_a_dtc_reply"));
  EXPECT_EQ(decodeDtcReply(DtcKind::Stored, {}).reason, QStringLiteral("not_a_dtc_reply"));
  EXPECT_EQ(decodeDtcReply(DtcKind::Stored, {QStringLiteral("43 01 3")}).reason,
            QStringLiteral("malformed_reply"));
  EXPECT_EQ(decodeDtcReply(DtcKind::Stored, {QStringLiteral("43 01 33 0")}).reason,
            QStringLiteral("malformed_reply"));
  EXPECT_EQ(decodeDtcReply(DtcKind::Stored, {QStringLiteral("43 01 3G")}).reason,
            QStringLiteral("malformed_reply"));
}

TEST(ObdDtcKindTest, KindNamesParseAndRoundTrip) {
  DtcKind kind = DtcKind::Pending;
  EXPECT_TRUE(parseDtcKind(QStringLiteral("stored"), &kind));
  EXPECT_EQ(kind, DtcKind::Stored);
  EXPECT_TRUE(parseDtcKind(QStringLiteral("pending"), &kind));
  EXPECT_EQ(kind, DtcKind::Pending);
  EXPECT_FALSE(parseDtcKind(QStringLiteral("clear"), &kind));
  EXPECT_EQ(dtcKindName(DtcKind::Stored), QStringLiteral("stored"));
  EXPECT_EQ(dtcKindName(DtcKind::Pending), QStringLiteral("pending"));
}

// Allowlist: reads only

TEST(ObdDtcAllowlistTest, StoredAndPendingReadsAreAllowed) {
  EXPECT_TRUE(Elm327Link::isAllowed(QStringLiteral("03")));
  EXPECT_TRUE(Elm327Link::isAllowed(QStringLiteral("07")));
}

TEST(ObdDtcAllowlistTest, ClearingCodesAndOtherModesAreRefused) {
  for (const char* command : {"04", "0A", "09", "02", "0", "030", "3", "0300"}) {
    EXPECT_FALSE(Elm327Link::isAllowed(QString::fromLatin1(command))) << command;
  }
}

// Reader

TEST(ObdDtcReaderTest, ReadsStoredCodesThroughTheLink) {
  ScriptedTransport transport({QStringLiteral("43 01 33\r\r>")});
  Elm327Link link(&transport);
  ObdPidReader reader(link);

  const ObdDtcResult result = reader.readDtcs(DtcKind::Stored);

  EXPECT_TRUE(result.ok);
  EXPECT_EQ(result.codes, QStringList({QStringLiteral("P0133")}));
  ASSERT_EQ(transport.written().size(), 1);
  EXPECT_EQ(transport.written().first(), QByteArrayLiteral("03\r"));
}

TEST(ObdDtcReaderTest, NoDataIsAnEmptySuccess) {
  ScriptedTransport transport({QStringLiteral("NO DATA\r\r>")});
  Elm327Link link(&transport);
  ObdPidReader reader(link);

  const ObdDtcResult result = reader.readDtcs(DtcKind::Pending);

  EXPECT_TRUE(result.ok);
  EXPECT_TRUE(result.codes.isEmpty());
}

TEST(ObdDtcReaderTest, AnAdapterErrorIsAFailureWithItsReason) {
  ScriptedTransport transport({QStringLiteral("?\r\r>")});
  Elm327Link link(&transport);
  ObdPidReader reader(link);

  const ObdDtcResult result = reader.readDtcs(DtcKind::Stored);

  EXPECT_FALSE(result.ok);
  EXPECT_FALSE(result.linkLost);
  EXPECT_FALSE(result.reason.isEmpty());
}

TEST(ObdDtcReaderTest, ALostLinkIsReportedAsLinkLoss) {
  ScriptedTransport transport({QStringLiteral("43 01 33\r\r>")});
  Elm327Link link(&transport);
  ObdPidReader reader(link);
  transport.close();

  const ObdDtcResult result = reader.readDtcs(DtcKind::Stored);

  EXPECT_FALSE(result.ok);
  EXPECT_TRUE(result.linkLost);
  EXPECT_EQ(result.reason, QStringLiteral("transport_closed"));
}
