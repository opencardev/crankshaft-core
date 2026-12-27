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
#include <QCoreApplication>
#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>

#include "../hal/transport/TcpTransport.h"

namespace {

// Qt's socket classes expect a core application. Created once, for the whole test binary.
void ensureCoreApplication() {
  if (QCoreApplication::instance()) {
    return;
  }
  static int argc = 1;
  static char name[] = "crankshaft-core-tests";
  static char* argv[] = {name, nullptr};
  static QCoreApplication app(argc, argv);
}

}  // namespace

TEST(TcpTransportTest, ConfigureAcceptsAHostPortAndTimeoutAndRefusesBadValues) {
  TcpTransport transport;

  EXPECT_FALSE(transport.configure(QStringLiteral("host"), QString()));
  EXPECT_FALSE(transport.configure(QStringLiteral("port"), 0));
  EXPECT_FALSE(transport.configure(QStringLiteral("port"), 70000));
  EXPECT_FALSE(transport.configure(QStringLiteral("connectTimeoutMs"), -1));
  EXPECT_FALSE(transport.configure(QStringLiteral("unknown"), 1));

  EXPECT_TRUE(transport.configure(QStringLiteral("host"), QStringLiteral("192.168.0.10")));
  EXPECT_TRUE(transport.configure(QStringLiteral("port"), 35000));
  EXPECT_TRUE(transport.configure(QStringLiteral("connectTimeoutMs"), 500));

  EXPECT_EQ(transport.getConfiguration(QStringLiteral("host")).toString(),
            QStringLiteral("192.168.0.10"));
  EXPECT_EQ(transport.getConfiguration(QStringLiteral("port")).toInt(), 35000);
  EXPECT_EQ(transport.getName(), QStringLiteral("tcp://192.168.0.10:35000"));
}

TEST(TcpTransportTest, OpenFailsWithoutAHostOrPort) {
  TcpTransport transport;

  EXPECT_FALSE(transport.open());
  EXPECT_EQ(transport.getState(), TransportState::ERROR);
}

TEST(TcpTransportTest, WritingWhileClosedReturnsAnError) {
  TcpTransport transport;
  EXPECT_EQ(transport.write(QByteArrayLiteral("ATZ\r")), -1);
  EXPECT_EQ(transport.bytesAvailable(), 0);
}

TEST(TcpTransportTest, WritesAndReadsThroughALoopbackServer) {
  ensureCoreApplication();

  QTcpServer server;
  ASSERT_TRUE(server.listen(QHostAddress::LocalHost, 0));

  TcpTransport transport;
  ASSERT_TRUE(transport.configure(QStringLiteral("host"), QStringLiteral("127.0.0.1")));
  ASSERT_TRUE(transport.configure(QStringLiteral("port"), server.serverPort()));
  ASSERT_TRUE(transport.open());
  EXPECT_TRUE(transport.isOpen());
  EXPECT_EQ(transport.getState(), TransportState::CONNECTED);

  ASSERT_TRUE(server.waitForNewConnection(3000));
  QTcpSocket* peer = server.nextPendingConnection();
  ASSERT_NE(peer, nullptr);

  const QByteArray command = QByteArrayLiteral("ATZ\r");
  EXPECT_EQ(transport.write(command), command.size());
  ASSERT_TRUE(peer->waitForReadyRead(3000));
  EXPECT_EQ(peer->readAll(), command);

  const QByteArray reply = QByteArrayLiteral("ELM327 v2.3\r\r>");
  peer->write(reply);
  ASSERT_TRUE(peer->waitForBytesWritten(3000));

  QByteArray received;
  while (!received.contains('>') && transport.waitForData(3000)) {
    received.append(transport.read());
  }
  EXPECT_EQ(received, reply);

  transport.close();
  EXPECT_FALSE(transport.isOpen());
  EXPECT_EQ(transport.getState(), TransportState::DISCONNECTED);
  peer->deleteLater();
}

TEST(TcpTransportTest, RefusedConnectionReportsAnErrorAndStaysClosed) {
  ensureCoreApplication();

  // Reserve a port, then release it, so nothing is listening there.
  quint16 port = 0;
  {
    QTcpServer probe;
    ASSERT_TRUE(probe.listen(QHostAddress::LocalHost, 0));
    port = probe.serverPort();
  }

  TcpTransport transport;
  ASSERT_TRUE(transport.configure(QStringLiteral("host"), QStringLiteral("127.0.0.1")));
  ASSERT_TRUE(transport.configure(QStringLiteral("port"), port));
  ASSERT_TRUE(transport.configure(QStringLiteral("connectTimeoutMs"), 1000));

  EXPECT_FALSE(transport.open());
  EXPECT_FALSE(transport.isOpen());
  EXPECT_EQ(transport.getState(), TransportState::ERROR);
}
