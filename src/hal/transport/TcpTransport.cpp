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

#include "TcpTransport.h"

#include <QTcpSocket>

namespace {
constexpr int kDefaultConnectTimeoutMs = 3000;
constexpr int kWriteTimeoutMs = 3000;
constexpr int kMaxPort = 65535;
}  // namespace

TcpTransport::TcpTransport(QObject* parent)
    : Transport(parent),
      m_socket(new QTcpSocket(this)),
      m_state(TransportState::DISCONNECTED),
      m_port(0),
      m_connectTimeoutMs(kDefaultConnectTimeoutMs) {}

TcpTransport::~TcpTransport() {
  m_socket->abort();
}

QString TcpTransport::getName() const {
  return QStringLiteral("tcp://%1:%2").arg(m_host).arg(m_port);
}

bool TcpTransport::open() {
  if (isOpen()) {
    return true;
  }
  if (m_host.isEmpty() || m_port == 0) {
    return fail(QStringLiteral("no host or port configured"));
  }

  setState(TransportState::CONNECTING);
  m_socket->connectToHost(m_host, m_port);
  if (!m_socket->waitForConnected(m_connectTimeoutMs)) {
    return fail(m_socket->errorString());
  }

  setState(TransportState::CONNECTED);
  emit connected();
  return true;
}

void TcpTransport::close() {
  const bool wasOpen = isOpen();
  m_socket->abort();
  setState(TransportState::DISCONNECTED);
  if (wasOpen) {
    emit disconnected();
  }
}

bool TcpTransport::isOpen() const {
  return m_socket->state() == QAbstractSocket::ConnectedState;
}

qint64 TcpTransport::write(const QByteArray& data) {
  if (!isOpen()) {
    return -1;
  }
  if (data.isEmpty()) {
    return 0;
  }
  // QTcpSocket::write only queues the bytes. The transport is synchronous, so wait
  // until they have left, and report failure if they did not.
  const qint64 written = m_socket->write(data);
  if (written < 0 || !m_socket->waitForBytesWritten(kWriteTimeoutMs)) {
    return -1;
  }
  return written;
}

QByteArray TcpTransport::read(qint64 maxSize) {
  if (maxSize <= 0) {
    return m_socket->readAll();
  }
  return m_socket->read(maxSize);
}

qint64 TcpTransport::bytesAvailable() const {
  return m_socket->bytesAvailable();
}

void TcpTransport::flush() {
  m_socket->waitForBytesWritten(kWriteTimeoutMs);
}

bool TcpTransport::waitForData(int timeoutMs) {
  if (bytesAvailable() > 0) {
    return true;
  }
  if (!isOpen()) {
    return false;
  }
  return m_socket->waitForReadyRead(timeoutMs);
}

bool TcpTransport::configure(const QString& key, const QVariant& value) {
  if (key == QLatin1String("host")) {
    const QString host = value.toString().trimmed();
    if (host.isEmpty()) {
      return false;
    }
    m_host = host;
    return true;
  }
  if (key == QLatin1String("port")) {
    bool ok = false;
    const int port = value.toInt(&ok);
    if (!ok || port < 1 || port > kMaxPort) {
      return false;
    }
    m_port = static_cast<quint16>(port);
    return true;
  }
  if (key == QLatin1String("connectTimeoutMs")) {
    bool ok = false;
    const int timeout = value.toInt(&ok);
    if (!ok || timeout <= 0) {
      return false;
    }
    m_connectTimeoutMs = timeout;
    return true;
  }
  return false;
}

QVariant TcpTransport::getConfiguration(const QString& key) const {
  if (key == QLatin1String("host")) {
    return m_host;
  }
  if (key == QLatin1String("port")) {
    return static_cast<int>(m_port);
  }
  if (key == QLatin1String("connectTimeoutMs")) {
    return m_connectTimeoutMs;
  }
  return {};
}

void TcpTransport::setState(TransportState state) {
  if (m_state == state) {
    return;
  }
  m_state = state;
  emit stateChanged(state);
}

bool TcpTransport::fail(const QString& reason) {
  m_socket->abort();
  setState(TransportState::ERROR);
  emit errorOccurred(reason);
  return false;
}
