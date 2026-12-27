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

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>

#include <QByteArray>
#include <QDBusInterface>
#include <QDBusReply>
#include <QObject>
#include <QString>
#include <QStringList>

#include "Transport.h"
#include "../wireless/BlueZDBusTypes.h"

class QThread;

/**
 * @brief The device and GATT characteristics a BLE adapter uses, from its adapter profile
 */
struct BleGattTarget {
  QString address;  // Device address, for example "AA:BB:CC:DD:EE:FF"
  QString serviceUuid;
  QString writeUuid;
  QString notifyUuid;
  bool writeWithoutResponse = true;
};

/**
 * @brief D-Bus paths of the device and of its service and characteristics
 */
struct BleGattPaths {
  QString device;
  QString service;
  QString write;
  QString notify;
};

/**
 * @brief Finds the BlueZ object of a device by its address (case-insensitive)
 * @return The object path, or an empty string if BlueZ does not know the device
 */
QString findBleDevicePath(const DBusManagedObjectMap& objects, const QString& address);

/**
 * @brief Finds the service and both characteristics under a device, by UUID
 * @return false unless every part is found under the same device
 */
bool findBleGattPaths(const DBusManagedObjectMap& objects, const QString& devicePath,
                      const BleGattTarget& target, BleGattPaths* paths);

/**
 * @brief Notification bytes waiting to be read, shared between the signal thread and the caller
 */
class BleNotificationBuffer {
 public:
  void append(const QByteArray& bytes);

  /**
   * @brief Removes and returns up to maxSize bytes. A maxSize of zero or less takes all.
   */
  QByteArray take(qint64 maxSize);

  qint64 size() const;
  void clear();

  /**
   * @brief Waits up to timeoutMs for bytes to arrive
   * @return true if there are bytes to read
   */
  bool waitFor(int timeoutMs);

 private:
  mutable std::mutex m_mutex;
  std::condition_variable m_arrived;
  QByteArray m_bytes;
};

/**
 * @brief Receives BlueZ PropertiesChanged signals for one characteristic
 *
 * The object lives on the notification thread, so Qt delivers each signal there and the
 * caller of read() never runs D-Bus code.
 */
class BleNotificationSink : public QObject {
  Q_OBJECT

 public:
  explicit BleNotificationSink(BleNotificationBuffer* buffer);

 public slots:
  void onPropertiesChanged(const QString& interfaceName, const QVariantMap& changed,
                           const QStringList& invalidated);

 private:
  BleNotificationBuffer* m_buffer;
};

/**
 * @brief Transport to a BLE serial adapter, through BlueZ GATT (ADR-0007)
 *
 * open() finds the device, requires that it is paired (the adapter encrypts its data
 * characteristics), connects it if needed, waits for services, and subscribes to notifications.
 * write() sends one command per GATT write. Nothing is written to the control characteristic,
 * because the caller only ever gives this class the write and notify UUIDs.
 *
 * OpenDIAG firmware (opendiag-firmware, ble_uart.c): pairing is Just Works with LE Secure
 * Connections and bonding, and it is only accepted while the adapter's 60 s pairing window is
 * open (opened by holding the button). Outside the window an unbonded peer is dropped, and a
 * bonded peer whose key the adapter has forgotten fails encryption. The adapter gives its one
 * data link to whichever client connects first, so a BLE session gets no replies while a USB
 * session holds it.
 */
class BleTransport : public Transport {
  Q_OBJECT

 public:
  explicit BleTransport(BleGattTarget target, int connectTimeoutMs = 10000,
                        QObject* parent = nullptr);
  ~BleTransport() override;

  TransportType getType() const override;
  QString getName() const override;
  bool open() override;
  void close() override;
  bool isOpen() const override;
  TransportState getState() const override;
  qint64 write(const QByteArray& data) override;
  QByteArray read(qint64 maxSize = 0) override;
  qint64 bytesAvailable() const override;
  void flush() override;
  bool configure(const QString& key, const QVariant& value) override;
  QVariant getConfiguration(const QString& key) const override;
  bool waitForData(int timeoutMs) override;

 private:
  bool fail(const QString& reason);
  bool waitForServices(const QString& devicePath);
  void stopNotifications();

  BleGattTarget m_target;
  int m_connectTimeoutMs;
  std::atomic<bool> m_open{false};
  BleGattPaths m_paths;
  BleNotificationBuffer m_buffer;

  std::unique_ptr<QDBusInterface> m_writeCharacteristic;
  std::unique_ptr<QDBusInterface> m_notifyCharacteristic;
  std::unique_ptr<QThread> m_notificationThread;
  std::unique_ptr<BleNotificationSink> m_sink;
};
