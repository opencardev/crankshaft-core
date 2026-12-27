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
#include <QList>
#include <QStringList>
#include <QVariant>

#include "../hal/obd/Elm327Framer.h"
#include "../hal/obd/Elm327Link.h"
#include "../hal/transport/Transport.h"

namespace {

// A transport that answers each write with the next scripted reply, as an adapter
// answers only after a command. Nothing blocks: waitForData() uses the base default,
// so a missing reply is a timeout straight away.
class ScriptedTransport : public Transport {
 public:
  explicit ScriptedTransport(const QStringList& replies = {}) : m_replies(replies) {}

  TransportType getType() const override {
    return TransportType::VIRTUAL;
  }
  QString getName() const override {
    return QStringLiteral("scripted");
  }
  bool open() override {
    m_open = true;
    return true;
  }
  void close() override {
    m_open = false;
  }
  bool isOpen() const override {
    return m_open;
  }
  TransportState getState() const override {
    return m_open ? TransportState::CONNECTED : TransportState::DISCONNECTED;
  }

  qint64 write(const QByteArray& data) override {
    if (!m_open) {
      return -1;
    }
    m_written.append(data);
    if (!m_replies.isEmpty()) {
      m_pending.append(m_replies.takeFirst().toLatin1());
    }
    return data.size();
  }

  QByteArray read(qint64 maxSize = 0) override {
    if (maxSize <= 0 || maxSize >= m_pending.size()) {
      const QByteArray all = m_pending;
      m_pending.clear();
      return all;
    }
    const QByteArray head = m_pending.left(maxSize);
    m_pending.remove(0, maxSize);
    return head;
  }

  qint64 bytesAvailable() const override {
    return m_pending.size();
  }
  void flush() override {}

  bool configure(const QString&, const QVariant&) override {
    return false;
  }
  QVariant getConfiguration(const QString&) const override {
    return {};
  }

  void inject(const QByteArray& bytes) {
    m_pending.append(bytes);
  }
  const QList<QByteArray>& written() const {
    return m_written;
  }

 private:
  bool m_open = true;
  QStringList m_replies;
  QByteArray m_pending;
  QList<QByteArray> m_written;
};

}  // namespace

// Framer

TEST(Elm327FramerTest, SplitsARepliesAcrossChunksAndDropsNulAndLineFeeds) {
  Elm327Framer framer;
  EXPECT_FALSE(framer.feed(QByteArrayLiteral("SEARCHING...\r7E8 03 41 0D 2")));
  EXPECT_TRUE(framer.feed(QByteArrayLiteral("A\r\n\0>")));

  EXPECT_EQ(framer.takeReply(),
            QStringList({QStringLiteral("SEARCHING..."), QStringLiteral("7E8 03 41 0D 2A")}));
}

TEST(Elm327FramerTest, KeepsBytesAfterThePromptForTheNextReply) {
  Elm327Framer framer;
  ASSERT_TRUE(framer.feed(QByteArrayLiteral("OK\r>NO DATA\r>")));

  EXPECT_EQ(framer.takeReply(), QStringList({QStringLiteral("OK")}));
  EXPECT_TRUE(framer.feed(QByteArray()));
  EXPECT_EQ(framer.takeReply(), QStringList({QStringLiteral("NO DATA")}));
}

TEST(Elm327FramerTest, TakeReplyWithoutAPromptReturnsNothing) {
  Elm327Framer framer;
  framer.feed(QByteArrayLiteral("partial"));
  EXPECT_TRUE(framer.takeReply().isEmpty());
}

TEST(Elm327FramerTest, ClearDropsAPartialReply) {
  Elm327Framer framer;
  framer.feed(QByteArrayLiteral("abc"));
  framer.clear();
  ASSERT_TRUE(framer.feed(QByteArrayLiteral(">")));
  EXPECT_TRUE(framer.takeReply().isEmpty());
}

// Allowlist

TEST(Elm327LinkAllowlistTest, NormaliseUpperCasesAndRemovesSpaces) {
  EXPECT_EQ(Elm327Link::normalise(QStringLiteral("at e0")), QStringLiteral("ATE0"));
  EXPECT_EQ(Elm327Link::normalise(QStringLiteral("01 0d")), QStringLiteral("010D"));
}

TEST(Elm327LinkAllowlistTest, SetupAndIdentificationCommandsAreAllowed) {
  for (const char* command : {"ATZ", "ATI", "ATE0", "ATL0", "ATS0", "ATH0", "ATRV", "ATDP", "ATDPN"}) {
    EXPECT_TRUE(Elm327Link::isAllowed(QString::fromLatin1(command))) << command;
  }
}

TEST(Elm327LinkAllowlistTest, Mode01PidRequestsAreAllowed) {
  EXPECT_TRUE(Elm327Link::isAllowed(QStringLiteral("010D")));
  EXPECT_TRUE(Elm327Link::isAllowed(QStringLiteral("0142")));
  EXPECT_TRUE(Elm327Link::isAllowed(QStringLiteral("01FF")));
}

TEST(Elm327LinkAllowlistTest, WriteClassAndUnknownCommandsAreRefused) {
  for (const char* command : {"ATSP6", "ATPP2AON", "ATPP0CSV10", "ATD", "ATCRA", "ATSH7DF",
                              "ATFE", "AT@1", "AT VIF PASSTHRU", "0901", "0100X", "010", "0G0D"}) {
    EXPECT_FALSE(Elm327Link::isAllowed(Elm327Link::normalise(QString::fromLatin1(command))))
        << command;
  }
}

TEST(Elm327LinkAllowlistTest, EmptyAndOverlongCommandsAreRefused) {
  EXPECT_FALSE(Elm327Link::isAllowed(QString()));
  EXPECT_FALSE(Elm327Link::isAllowed(QStringLiteral("01010101010101010101010101")));
}

// Exchange

TEST(Elm327LinkExchangeTest, SendsTheNormalisedCommandWithACarriageReturn) {
  ScriptedTransport transport({QStringLiteral("OK\r\r>")});
  Elm327Link link(&transport);

  const ElmReply reply = link.exchange(QStringLiteral("at e0"), 1000);

  EXPECT_EQ(reply.status, ElmStatus::Ok);
  EXPECT_EQ(reply.lines, QStringList({QStringLiteral("OK")}));
  ASSERT_EQ(transport.written().size(), 1);
  EXPECT_EQ(transport.written().first(), QByteArrayLiteral("ATE0\r"));
}

TEST(Elm327LinkExchangeTest, ReturnsDataLinesForAPidRequestAndDropsSearchingNoise) {
  ScriptedTransport transport({QStringLiteral("SEARCHING...\r7E8 06 41 0D 3C\r\r>")});
  Elm327Link link(&transport);

  const ElmReply reply = link.exchange(QStringLiteral("01 0d"), 1000);

  EXPECT_EQ(reply.status, ElmStatus::Ok);
  EXPECT_EQ(reply.lines, QStringList({QStringLiteral("7E8 06 41 0D 3C")}));
}

TEST(Elm327LinkExchangeTest, EchoedCommandIsNotReturnedAsData) {
  ScriptedTransport transport({QStringLiteral("ATI\rELM327 v2.3\r\r>")});
  Elm327Link link(&transport);

  const ElmReply reply = link.exchange(QStringLiteral("ATI"), 1000);

  EXPECT_EQ(reply.status, ElmStatus::Ok);
  EXPECT_EQ(reply.lines, QStringList({QStringLiteral("ELM327 v2.3")}));
}

TEST(Elm327LinkExchangeTest, NoDataIsItsOwnStatus) {
  ScriptedTransport transport({QStringLiteral("NO DATA\r\r>")});
  Elm327Link link(&transport);

  const ElmReply reply = link.exchange(QStringLiteral("010D"), 1000);

  EXPECT_EQ(reply.status, ElmStatus::NoData);
  EXPECT_EQ(reply.reason, QStringLiteral("NO DATA"));
  EXPECT_TRUE(reply.lines.isEmpty());
}

TEST(Elm327LinkExchangeTest, AdapterErrorRepliesAreReportedWithTheirText) {
  for (const char* error : {"?", "CAN ERROR", "BUS ERROR", "STOPPED", "UNABLE TO CONNECT",
                            "BUFFER FULL", "ERR94", "<RX ERROR"}) {
    ScriptedTransport transport({QStringLiteral("%1\r\r>").arg(QString::fromLatin1(error))});
    Elm327Link link(&transport);

    const ElmReply reply = link.exchange(QStringLiteral("0100"), 1000);

    EXPECT_EQ(reply.status, ElmStatus::AdapterError) << error;
    EXPECT_EQ(reply.reason, QString::fromLatin1(error)) << error;
  }
}

TEST(Elm327LinkExchangeTest, RefusedCommandsAreNeverWritten) {
  for (const char* command : {"ATSP6", "ATPP2AON", "ATD", "0901", "ATZ\rATSP6"}) {
    ScriptedTransport transport({QStringLiteral(">")});
    Elm327Link link(&transport);

    const ElmReply reply = link.exchange(QString::fromLatin1(command), 1000);

    EXPECT_EQ(reply.status, ElmStatus::Refused) << command;
    EXPECT_EQ(reply.reason, QStringLiteral("command_not_allowed")) << command;
    EXPECT_TRUE(transport.written().isEmpty()) << command;
  }
}

TEST(Elm327LinkExchangeTest, ClosedTransportIsRefusedBeforeAnyWrite) {
  ScriptedTransport transport({QStringLiteral("OK\r>")});
  transport.close();
  Elm327Link link(&transport);

  const ElmReply reply = link.exchange(QStringLiteral("ATZ"), 1000);

  EXPECT_EQ(reply.status, ElmStatus::TransportError);
  EXPECT_EQ(reply.reason, QStringLiteral("transport_closed"));
  EXPECT_TRUE(transport.written().isEmpty());
}

TEST(Elm327LinkExchangeTest, NoPromptBeforeTheDeadlineIsATimeout) {
  ScriptedTransport transport;
  Elm327Link link(&transport);

  const ElmReply reply = link.exchange(QStringLiteral("ATI"), 50);

  EXPECT_EQ(reply.status, ElmStatus::Timeout);
  EXPECT_EQ(reply.reason, QStringLiteral("timeout"));
}

TEST(Elm327LinkExchangeTest, BytesLeftFromAnEarlierCommandAreDrainedFirst) {
  ScriptedTransport transport({QStringLiteral("OK\r>")});
  transport.inject(QByteArrayLiteral("OLD REPLY\r>"));
  Elm327Link link(&transport);

  const ElmReply reply = link.exchange(QStringLiteral("ATE0"), 1000);

  EXPECT_EQ(reply.status, ElmStatus::Ok);
  EXPECT_EQ(reply.lines, QStringList({QStringLiteral("OK")}));
}
