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

#include "../hal/transport/UARTTransport.h"
#include "TestSupport.h"

TEST(UARTTransportTest, ConfigureRefusesUnsupportedValuesAndKeepsTheOldOnes) {
  UARTTransport transport(QStringLiteral("/dev/null"));

  EXPECT_FALSE(transport.configure(QStringLiteral("baudRate"), 1234));
  EXPECT_FALSE(transport.configure(QStringLiteral("dataBits"), 9));
  EXPECT_FALSE(transport.configure(QStringLiteral("parity"), QStringLiteral("mark")));
  EXPECT_FALSE(transport.configure(QStringLiteral("stopBits"), 3));
  EXPECT_FALSE(transport.configure(QStringLiteral("flowControl"), QStringLiteral("magic")));
  EXPECT_FALSE(transport.configure(QStringLiteral("unknown"), 1));

  EXPECT_EQ(transport.getConfiguration(QStringLiteral("baudRate")).toInt(), 9600);
  EXPECT_EQ(transport.getConfiguration(QStringLiteral("parity")).toString(),
            QStringLiteral("none"));
}

TEST(UARTTransportTest, ConfigureAcceptsTheSupportedValues) {
  UARTTransport transport(QStringLiteral("/dev/null"));

  EXPECT_TRUE(transport.configure(QStringLiteral("baudRate"), 115200));
  EXPECT_TRUE(transport.configure(QStringLiteral("dataBits"), 7));
  EXPECT_TRUE(transport.configure(QStringLiteral("parity"), QStringLiteral("even")));
  EXPECT_TRUE(transport.configure(QStringLiteral("stopBits"), 2));
  EXPECT_TRUE(transport.configure(QStringLiteral("flowControl"), QStringLiteral("hardware")));

  EXPECT_EQ(transport.getConfiguration(QStringLiteral("baudRate")).toInt(), 115200);
  EXPECT_EQ(transport.getConfiguration(QStringLiteral("flowControl")).toString(),
            QStringLiteral("hardware"));
}

TEST(UARTTransportTest, PortCannotChangeWhileOpen) {
  PseudoTerminal terminal;
  ASSERT_TRUE(terminal.valid());

  UARTTransport transport(terminal.slavePath());
  ASSERT_TRUE(transport.open());

  EXPECT_FALSE(transport.configure(QStringLiteral("port"), QStringLiteral("/dev/null")));
  transport.close();
}

TEST(UARTTransportTest, OpenFailsOnAMissingPortAndReportsAnError) {
  UARTTransport transport(QStringLiteral("/dev/crankshaft-no-such-port"));

  EXPECT_FALSE(transport.open());
  EXPECT_FALSE(transport.isOpen());
  EXPECT_EQ(transport.getState(), TransportState::ERROR);
}

TEST(UARTTransportTest, ClosedPortRefusesIoWithoutTouchingAnything) {
  UARTTransport transport(QStringLiteral("/dev/null"));

  EXPECT_EQ(transport.write(QByteArrayLiteral("ATZ\r")), -1);
  EXPECT_TRUE(transport.read().isEmpty());
  EXPECT_EQ(transport.bytesAvailable(), 0);
  EXPECT_FALSE(transport.waitForData(10));
}

TEST(UARTTransportTest, WritesAndReadsThroughThePort) {
  PseudoTerminal terminal;
  ASSERT_TRUE(terminal.valid());

  UARTTransport transport(terminal.slavePath());
  ASSERT_TRUE(transport.open());
  EXPECT_EQ(transport.getState(), TransportState::CONNECTED);

  const QByteArray command = QByteArrayLiteral("ATZ\r");
  EXPECT_EQ(transport.write(command), command.size());
  EXPECT_EQ(terminal.readFromTransport(2000), command);

  const QByteArray reply = QByteArrayLiteral("ELM327 v2.3\r\r>");
  terminal.writeToTransport(reply);
  ASSERT_TRUE(transport.waitForData(2000));

  QByteArray received;
  while (!received.contains('>') && transport.waitForData(2000)) {
    received.append(transport.read());
  }
  EXPECT_EQ(received, reply);

  transport.close();
  EXPECT_EQ(transport.getState(), TransportState::DISCONNECTED);
}

TEST(UARTTransportTest, WaitForDataTimesOutWhenNothingArrives) {
  PseudoTerminal terminal;
  ASSERT_TRUE(terminal.valid());

  UARTTransport transport(terminal.slavePath());
  ASSERT_TRUE(transport.open());

  EXPECT_FALSE(transport.waitForData(50));
  transport.close();
}

TEST(UARTTransportTest, ConfiguredSettingsReachTheDevice) {
  PseudoTerminal terminal;
  ASSERT_TRUE(terminal.valid());

  UARTTransport transport(terminal.slavePath());
  ASSERT_TRUE(transport.configure(QStringLiteral("baudRate"), 38400));
  ASSERT_TRUE(transport.open());

  // The pty driver fixes data bits at 8 and clears PARENB on readback, so parity and data
  // bits cannot be checked on a pty. Only the speed can be read back here.
  const termios tio = terminal.slaveSettings();
  EXPECT_EQ(cfgetospeed(&tio), static_cast<speed_t>(B38400));
  transport.close();
}

TEST(UARTTransportTest, ChangingASettingWhileOpenAppliesIt) {
  PseudoTerminal terminal;
  ASSERT_TRUE(terminal.valid());

  UARTTransport transport(terminal.slavePath());
  ASSERT_TRUE(transport.open());
  ASSERT_TRUE(transport.configure(QStringLiteral("baudRate"), 115200));

  const termios tio = terminal.slaveSettings();
  EXPECT_EQ(cfgetospeed(&tio), static_cast<speed_t>(B115200));
  transport.close();
}
