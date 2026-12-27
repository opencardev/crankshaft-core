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

#include "Transport.h"

class QTcpSocket;

/**
 * @brief TCP transport, used by WiFi OBD adapters
 *
 * Generic ELM327 WiFi adapters expose a TCP socket, typically at 192.168.0.10:35000.
 * Nothing here decides whether WiFi may be used. The OBD service checks
 * core.obd.wifi_enabled before it creates this transport.
 *
 * Configuration keys:
 *   - "host": IP address or host name (required)
 *   - "port": TCP port, 1-65535 (required)
 *   - "connectTimeoutMs": how long open() waits for the connection (default 3000)
 */
class TcpTransport : public Transport {
  Q_OBJECT

 public:
  explicit TcpTransport(QObject* parent = nullptr);
  ~TcpTransport() override;

  TransportType getType() const override {
    return TransportType::WIFI;
  }
  QString getName() const override;

  bool open() override;
  void close() override;
  bool isOpen() const override;
  TransportState getState() const override {
    return m_state;
  }

  qint64 write(const QByteArray& data) override;
  QByteArray read(qint64 maxSize = 0) override;
  qint64 bytesAvailable() const override;
  void flush() override;
  bool waitForData(int timeoutMs) override;

  bool configure(const QString& key, const QVariant& value) override;
  QVariant getConfiguration(const QString& key) const override;

 private:
  void setState(TransportState state);
  bool fail(const QString& reason);

  QTcpSocket* m_socket;
  TransportState m_state;
  QString m_host;
  quint16 m_port;
  int m_connectTimeoutMs;
};
