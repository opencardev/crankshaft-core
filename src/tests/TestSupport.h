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

#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <termios.h>
#include <unistd.h>

#include <atomic>
#include <thread>

#include <QByteArray>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVariant>

#include "../hal/transport/Transport.h"

// Test doubles shared by the transport, link and OBD tests.

// A transport that answers each write with the next scripted reply, as an adapter answers only
// after a command. Nothing blocks: waitForData() uses the base default, so a missing reply is a
// timeout straight away.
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

// A pseudo-terminal pair. A transport opens the slave as if it were a serial port, and the test
// reads and writes the master as the device on the other end of the cable.
class PseudoTerminal {
 public:
  PseudoTerminal() {
    m_master = posix_openpt(O_RDWR | O_NOCTTY);
    if (m_master < 0 || grantpt(m_master) != 0 || unlockpt(m_master) != 0) {
      return;
    }
    m_slavePath = QString::fromLocal8Bit(ptsname(m_master));
  }
  ~PseudoTerminal() {
    if (m_master >= 0) {
      ::close(m_master);
    }
  }
  PseudoTerminal(const PseudoTerminal&) = delete;
  PseudoTerminal& operator=(const PseudoTerminal&) = delete;

  bool valid() const {
    return m_master >= 0 && !m_slavePath.isEmpty();
  }
  const QString& slavePath() const {
    return m_slavePath;
  }
  int masterFd() const {
    return m_master;
  }

  // Reads what the transport wrote, waiting up to timeoutMs for the first bytes.
  QByteArray readFromTransport(int timeoutMs) {
    pollfd pfd{m_master, POLLIN, 0};
    if (poll(&pfd, 1, timeoutMs) <= 0) {
      return {};
    }
    char buffer[256];
    const ssize_t n = ::read(m_master, buffer, sizeof(buffer));
    return n > 0 ? QByteArray(buffer, static_cast<int>(n)) : QByteArray();
  }

  void writeToTransport(const QByteArray& bytes) {
    ::write(m_master, bytes.constData(), bytes.size());
  }

  // Reads the termios settings of the slave through a second descriptor, as an outside tool
  // would see them.
  termios slaveSettings() const {
    termios tio{};
    const int fd = ::open(m_slavePath.toLocal8Bit().constData(), O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd >= 0) {
      tcgetattr(fd, &tio);
      ::close(fd);
    }
    return tio;
  }

 private:
  int m_master = -1;
  QString m_slavePath;
};

// Plays an ELM327 on the master end of a pseudo-terminal. Each command read from the device
// gets its reply from a table, or "?" if the command is not in the table. Commands are
// recorded in the order they arrived.
class FakeAdapter {
 public:
  FakeAdapter(int masterFd, const QMap<QString, QString>& replies)
      : m_fd(masterFd), m_replies(replies), m_thread([this] { run(); }) {}

  ~FakeAdapter() {
    stop();
  }

  // Joins the thread. Commands are read from received() only after this returns.
  void stop() {
    m_stop = true;
    if (m_thread.joinable()) {
      m_thread.join();
    }
  }

  const QStringList& received() const {
    return m_received;
  }

 private:
  void run() {
    QByteArray pending;
    while (!m_stop) {
      pollfd pfd{m_fd, POLLIN, 0};
      if (poll(&pfd, 1, 20) <= 0) {
        continue;
      }
      char buffer[256];
      const ssize_t n = ::read(m_fd, buffer, sizeof(buffer));
      if (n <= 0) {
        continue;
      }
      pending.append(buffer, static_cast<int>(n));

      int cr = pending.indexOf('\r');
      while (cr >= 0) {
        const QString command = QString::fromLatin1(pending.left(cr)).trimmed();
        pending.remove(0, cr + 1);
        if (!command.isEmpty()) {
          m_received.append(command);
          const QString reply = m_replies.value(command, QStringLiteral("?"));
          const QByteArray out = (reply + QStringLiteral("\r\r>")).toLatin1();
          ::write(m_fd, out.constData(), out.size());
        }
        cr = pending.indexOf('\r');
      }
    }
  }

  int m_fd;
  QMap<QString, QString> m_replies;
  QStringList m_received;
  std::atomic<bool> m_stop{false};
  std::thread m_thread;
};

// The replies of an adapter that is set up and has a car on the bus. 0D is 60 km/h and 42 is
// 0x3A98 mV, which is 15000 mV (15.0 V).
inline QMap<QString, QString> carAdapterReplies() {
  return {
      {QStringLiteral("ATZ"), QStringLiteral("ELM327 v2.3")},
      {QStringLiteral("ATE0"), QStringLiteral("OK")},
      {QStringLiteral("ATL0"), QStringLiteral("OK")},
      {QStringLiteral("ATS0"), QStringLiteral("OK")},
      {QStringLiteral("ATH0"), QStringLiteral("OK")},
      {QStringLiteral("010D"), QStringLiteral("410D3C")},
      {QStringLiteral("0142"), QStringLiteral("41423A98")},
  };
}
