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
#include "../hal/obd/ObdMode01.h"
#include "../hal/transport/UARTTransport.h"
#include "TestSupport.h"

// Decoding

TEST(ObdMode01DecodeTest, SpeedIsOneByteInKilometresPerHour) {
  const ObdPidValue value = decodeMode01Reply(kPidVehicleSpeed, QStringLiteral("410D3C"));
  EXPECT_TRUE(value.ok);
  EXPECT_DOUBLE_EQ(value.value, 60.0);
}

TEST(ObdMode01DecodeTest, VoltageIsTwoBytesOverAThousand) {
  const ObdPidValue value = decodeMode01Reply(kPidControlModuleVoltage, QStringLiteral("41423A98"));
  EXPECT_TRUE(value.ok);
  EXPECT_NEAR(value.value, 15.0, 1e-9);
}

TEST(ObdMode01DecodeTest, SpacesAndLowerCaseAreAccepted) {
  const ObdPidValue value = decodeMode01Reply(kPidVehicleSpeed, QStringLiteral("41 0d 3c"));
  EXPECT_TRUE(value.ok);
  EXPECT_DOUBLE_EQ(value.value, 60.0);
}

TEST(ObdMode01DecodeTest, TrailingBytesAreIgnored) {
  const ObdPidValue value = decodeMode01Reply(kPidVehicleSpeed, QStringLiteral("410D3CFF"));
  EXPECT_TRUE(value.ok);
  EXPECT_DOUBLE_EQ(value.value, 60.0);
}

TEST(ObdMode01DecodeTest, AReplyForAnotherPidIsRefused) {
  const ObdPidValue value = decodeMode01Reply(kPidVehicleSpeed, QStringLiteral("410C1A2B"));
  EXPECT_FALSE(value.ok);
  EXPECT_EQ(value.reason, QStringLiteral("not_this_pid"));
}

TEST(ObdMode01DecodeTest, AnErrorReplyIsNotAPidReply) {
  const ObdPidValue value = decodeMode01Reply(kPidVehicleSpeed, QStringLiteral("7F0112"));
  EXPECT_FALSE(value.ok);
  EXPECT_EQ(value.reason, QStringLiteral("not_this_pid"));
}

TEST(ObdMode01DecodeTest, ShortAndMalformedRepliesAreRefused) {
  EXPECT_EQ(decodeMode01Reply(kPidVehicleSpeed, QStringLiteral("410D")).reason,
            QStringLiteral("short_reply"));
  EXPECT_EQ(decodeMode01Reply(kPidControlModuleVoltage, QStringLiteral("41423A")).reason,
            QStringLiteral("short_reply"));
  EXPECT_EQ(decodeMode01Reply(kPidVehicleSpeed, QStringLiteral("41 0D 3G")).reason,
            QStringLiteral("malformed_reply"));
}

TEST(ObdMode01DecodeTest, PidsOutsideTheSpikeAreRefused) {
  const ObdPidValue value = decodeMode01Reply(0x0C, QStringLiteral("410C1A2B"));
  EXPECT_FALSE(value.ok);
  EXPECT_EQ(value.reason, QStringLiteral("unsupported_pid"));
}

TEST(ObdMode01InfoTest, SpikePidsHaveNamesAndUnits) {
  const ObdPidInfo* speed = obdPidInfo(kPidVehicleSpeed);
  ASSERT_NE(speed, nullptr);
  EXPECT_EQ(speed->name, QStringLiteral("vehicle_speed"));
  EXPECT_EQ(speed->unit, QStringLiteral("km/h"));

  const ObdPidInfo* voltage = obdPidInfo(kPidControlModuleVoltage);
  ASSERT_NE(voltage, nullptr);
  EXPECT_EQ(voltage->unit, QStringLiteral("V"));

  EXPECT_EQ(obdPidInfo(0x0C), nullptr);
  EXPECT_EQ(obdSpikePids(), QList<quint8>({kPidVehicleSpeed, kPidControlModuleVoltage}));
}

// Reader

TEST(ObdPidReaderTest, UnsupportedPidIsRefusedBeforeAnyByteIsSent) {
  ScriptedTransport transport({QStringLiteral("410C1A2B\r>")});
  Elm327Link link(&transport);
  ObdPidReader reader(link);

  const ObdPidValue value = reader.read(0x0C);

  EXPECT_FALSE(value.ok);
  EXPECT_EQ(value.reason, QStringLiteral("unsupported_pid"));
  EXPECT_TRUE(transport.written().isEmpty());
}

TEST(ObdPidReaderTest, NoDataIsReportedAsItsReason) {
  ScriptedTransport transport({QStringLiteral("NO DATA\r\r>")});
  Elm327Link link(&transport);
  ObdPidReader reader(link);

  const ObdPidValue value = reader.read(kPidVehicleSpeed);

  EXPECT_FALSE(value.ok);
  EXPECT_EQ(value.reason, QStringLiteral("NO DATA"));
}

TEST(ObdPidReaderTest, TheMatchingLineIsUsedWhenAnotherComesFirst) {
  ScriptedTransport transport({QStringLiteral("410C1A2B\r410D3C\r\r>")});
  Elm327Link link(&transport);
  ObdPidReader reader(link);

  const ObdPidValue value = reader.read(kPidVehicleSpeed);

  EXPECT_TRUE(value.ok);
  EXPECT_DOUBLE_EQ(value.value, 60.0);
}

TEST(ObdPidReaderTest, ARequestWithNoMatchingLineFails) {
  ScriptedTransport transport({QStringLiteral("410C1A2B\r\r>")});
  Elm327Link link(&transport);
  ObdPidReader reader(link);

  const ObdPidValue value = reader.read(kPidVehicleSpeed);

  EXPECT_FALSE(value.ok);
  EXPECT_EQ(value.reason, QStringLiteral("no_matching_reply"));
}

TEST(ObdPidReaderTest, InitialiseSendsTheSetupInOrder) {
  ScriptedTransport transport({QStringLiteral("ELM327 v2.3\r\r>"), QStringLiteral("OK\r\r>"),
                               QStringLiteral("OK\r\r>"), QStringLiteral("OK\r\r>"),
                               QStringLiteral("OK\r\r>")});
  Elm327Link link(&transport);
  ObdPidReader reader(link);

  EXPECT_TRUE(reader.initialise().ok);

  const QList<QByteArray> sent = transport.written();
  ASSERT_EQ(sent.size(), 5);
  EXPECT_EQ(sent[0], QByteArrayLiteral("ATZ\r"));
  EXPECT_EQ(sent[1], QByteArrayLiteral("ATE0\r"));
  EXPECT_EQ(sent[2], QByteArrayLiteral("ATL0\r"));
  EXPECT_EQ(sent[3], QByteArrayLiteral("ATS0\r"));
  EXPECT_EQ(sent[4], QByteArrayLiteral("ATH0\r"));
}

TEST(ObdPidReaderTest, InitialiseStopsAtTheFirstFailedCommand) {
  ScriptedTransport transport({QStringLiteral("ELM327 v2.3\r\r>"), QStringLiteral("?\r\r>")});
  Elm327Link link(&transport);
  ObdPidReader reader(link);

  const ObdCommandStatus status = reader.initialise();
  EXPECT_FALSE(status.ok);
  EXPECT_FALSE(status.linkLost);
  EXPECT_EQ(status.reason, QStringLiteral("?"));
  EXPECT_EQ(transport.written().size(), 2);
}

TEST(ObdPidReaderTest, InitialiseUsesTheProfileEchoAndLinefeeds) {
  ScriptedTransport transport({QStringLiteral("ELM327 v2.3\r\r>"), QStringLiteral("OK\r\r>"),
                               QStringLiteral("OK\r\r>"), QStringLiteral("OK\r\r>"),
                               QStringLiteral("OK\r\r>")});
  Elm327Link link(&transport);
  ObdInitOptions init;
  init.echo = true;
  init.linefeeds = true;
  ObdPidReader reader(link, init);

  EXPECT_TRUE(reader.initialise().ok);

  const QList<QByteArray> sent = transport.written();
  ASSERT_EQ(sent.size(), 5);
  EXPECT_EQ(sent[1], QByteArrayLiteral("ATE1\r"));
  EXPECT_EQ(sent[2], QByteArrayLiteral("ATL1\r"));
}

TEST(ObdPidReaderTest, ALostLinkIsReportedAsLinkLoss) {
  ScriptedTransport transport({QStringLiteral("ELM327 v2.3\r\r>")});
  Elm327Link link(&transport);
  ObdPidReader reader(link);
  transport.close();

  const ObdCommandStatus status = reader.initialise();

  EXPECT_FALSE(status.ok);
  EXPECT_TRUE(status.linkLost);
  EXPECT_EQ(status.reason, QStringLiteral("transport_closed"));
}

// End to end, through the real serial transport on a pseudo-terminal

TEST(ObdPidReaderEndToEndTest, ReadsSpeedAndVoltageThroughAPort) {
  PseudoTerminal terminal;
  ASSERT_TRUE(terminal.valid());
  FakeAdapter adapter(terminal.masterFd(), carAdapterReplies());

  UARTTransport transport(terminal.slavePath());
  ASSERT_TRUE(transport.open());
  Elm327Link link(&transport);
  ObdPidReader reader(link);

  ASSERT_TRUE(reader.initialise().ok);

  const ObdPidValue speed = reader.read(kPidVehicleSpeed);
  EXPECT_TRUE(speed.ok) << speed.reason.toStdString();
  EXPECT_DOUBLE_EQ(speed.value, 60.0);

  const ObdPidValue voltage = reader.read(kPidControlModuleVoltage);
  EXPECT_TRUE(voltage.ok) << voltage.reason.toStdString();
  EXPECT_NEAR(voltage.value, 15.0, 1e-9);

  transport.close();
  adapter.stop();
  EXPECT_EQ(adapter.received(), QStringList({QStringLiteral("ATZ"), QStringLiteral("ATE0"),
                                             QStringLiteral("ATL0"), QStringLiteral("ATS0"),
                                             QStringLiteral("ATH0"), QStringLiteral("010D"),
                                             QStringLiteral("0142")}));
}
