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

#include "BleTransport.h"

#include <chrono>

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVariant>
#include <QDebug>
#include <QElapsedTimer>
#include <QThread>

namespace {

constexpr int kServicesPollMs = 100;

// BlueZ reports UUIDs and addresses in one case, and configuration may use the other.
bool sameText(const QString& a, const QString& b) {
  return a.compare(b, Qt::CaseInsensitive) == 0;
}

bool isChildPath(const QString& path, const QString& parent) {
  return path.startsWith(parent + QLatin1Char('/'));
}

// The first object under parent that has the interface and a matching UUID, or empty.
QString findChildByUuid(const DBusManagedObjectMap& objects, const QString& parent,
                        const char* interfaceName, const QString& uuid) {
  for (auto it = objects.constBegin(); it != objects.constEnd(); ++it) {
    const QString path = it.key().path();
    if (!isChildPath(path, parent) || !it.value().contains(QLatin1String(interfaceName))) {
      continue;
    }
    if (sameText(it.value().value(QLatin1String(interfaceName)).value(QStringLiteral("UUID")).toString(),
                 uuid)) {
      return path;
    }
  }
  return {};
}

DBusManagedObjectMap managedObjects() {
  registerBlueZDBusTypes();
  QDBusInterface manager(BLUEZ_SERVICE, QStringLiteral("/"), DBUS_OBJECT_MANAGER_INTERFACE,
                         QDBusConnection::systemBus());
  QDBusReply<DBusManagedObjectMap> reply = manager.call(QStringLiteral("GetManagedObjects"));
  return reply.isValid() ? reply.value() : DBusManagedObjectMap();
}

}  // namespace

QString findBleDevicePath(const DBusManagedObjectMap& objects, const QString& address) {
  for (auto it = objects.constBegin(); it != objects.constEnd(); ++it) {
    if (!it.value().contains(QLatin1String(BLUEZ_DEVICE_INTERFACE))) {
      continue;
    }
    const QString deviceAddress =
        it.value().value(QLatin1String(BLUEZ_DEVICE_INTERFACE)).value(QStringLiteral("Address")).toString();
    if (sameText(deviceAddress, address)) {
      return it.key().path();
    }
  }
  return {};
}

bool findBleGattPaths(const DBusManagedObjectMap& objects, const QString& devicePath,
                      const BleGattTarget& target, BleGattPaths* paths) {
  BleGattPaths found;
  found.device = devicePath;
  found.service = findChildByUuid(objects, devicePath, BLUEZ_GATT_SERVICE_INTERFACE,
                                  target.serviceUuid);
  if (found.service.isEmpty()) {
    return false;
  }
  found.write = findChildByUuid(objects, found.service, BLUEZ_GATT_CHARACTERISTIC_INTERFACE,
                                target.writeUuid);
  found.notify = findChildByUuid(objects, found.service, BLUEZ_GATT_CHARACTERISTIC_INTERFACE,
                                 target.notifyUuid);
  if (found.write.isEmpty() || found.notify.isEmpty()) {
    return false;
  }
  *paths = found;
  return true;
}

void BleNotificationBuffer::append(const QByteArray& bytes) {
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_bytes.append(bytes);
  }
  m_arrived.notify_all();
}

QByteArray BleNotificationBuffer::take(qint64 maxSize) {
  std::lock_guard<std::mutex> lock(m_mutex);
  if (maxSize <= 0 || maxSize >= m_bytes.size()) {
    QByteArray all = m_bytes;
    m_bytes.clear();
    return all;
  }
  QByteArray head = m_bytes.left(maxSize);
  m_bytes.remove(0, maxSize);
  return head;
}

qint64 BleNotificationBuffer::size() const {
  std::lock_guard<std::mutex> lock(m_mutex);
  return m_bytes.size();
}

void BleNotificationBuffer::clear() {
  std::lock_guard<std::mutex> lock(m_mutex);
  m_bytes.clear();
}

bool BleNotificationBuffer::waitFor(int timeoutMs) {
  std::unique_lock<std::mutex> lock(m_mutex);
  m_arrived.wait_for(lock, std::chrono::milliseconds(timeoutMs),
                     [this] { return !m_bytes.isEmpty(); });
  return !m_bytes.isEmpty();
}

BleNotificationSink::BleNotificationSink(BleNotificationBuffer* buffer) : m_buffer(buffer) {}

void BleNotificationSink::onPropertiesChanged(const QString& interfaceName,
                                              const QVariantMap& changed, const QStringList&) {
  if (interfaceName != QLatin1String(BLUEZ_GATT_CHARACTERISTIC_INTERFACE)) {
    return;
  }
  const auto value = changed.constFind(QStringLiteral("Value"));
  if (value == changed.constEnd()) {
    return;
  }
  QVariant bytes = value.value();
  if (bytes.userType() == qMetaTypeId<QDBusVariant>()) {
    bytes = bytes.value<QDBusVariant>().variant();
  }
  m_buffer->append(bytes.toByteArray());
}

BleTransport::BleTransport(BleGattTarget target, int connectTimeoutMs, QObject* parent)
    : Transport(parent), m_target(std::move(target)), m_connectTimeoutMs(connectTimeoutMs) {}

BleTransport::~BleTransport() {
  close();
}

TransportType BleTransport::getType() const {
  return TransportType::BLUETOOTH;
}

QString BleTransport::getName() const {
  return QStringLiteral("ble:%1").arg(m_target.address);
}

bool BleTransport::open() {
  if (m_open) {
    return true;
  }
  registerBlueZDBusTypes();
  QDBusConnection bus = QDBusConnection::systemBus();
  if (!bus.isConnected()) {
    return fail(QStringLiteral("bus_unavailable"));
  }

  const DBusManagedObjectMap objects = managedObjects();
  const QString devicePath = findBleDevicePath(objects, m_target.address);
  if (devicePath.isEmpty()) {
    return fail(QStringLiteral("device_not_found"));
  }
  m_paths.device = devicePath;

  // The adapter encrypts its data characteristics, so BlueZ refuses them until the device is
  // paired. Pairing is done from the UI, not here.
  const QVariantMap device =
      objects.value(QDBusObjectPath(devicePath)).value(QLatin1String(BLUEZ_DEVICE_INTERFACE));
  if (!device.value(QStringLiteral("Paired")).toBool()) {
    return fail(QStringLiteral("not_paired"));
  }

  QDBusInterface deviceInterface(BLUEZ_SERVICE, devicePath, BLUEZ_DEVICE_INTERFACE, bus);
  if (!device.value(QStringLiteral("Connected")).toBool() &&
      deviceInterface.call(QStringLiteral("Connect")).type() != QDBusMessage::ReplyMessage) {
    return fail(QStringLiteral("connect_failed"));
  }
  if (!waitForServices(devicePath)) {
    return fail(QStringLiteral("services_not_resolved"));
  }

  if (!findBleGattPaths(managedObjects(), devicePath, m_target, &m_paths)) {
    return fail(QStringLiteral("gatt_not_found"));
  }

  // Notifications are received on their own thread, so read() never runs D-Bus code.
  m_notificationThread = std::make_unique<QThread>();
  m_sink = std::make_unique<BleNotificationSink>(&m_buffer);
  m_sink->moveToThread(m_notificationThread.get());
  m_notificationThread->start();
  if (!bus.connect(QLatin1String(BLUEZ_SERVICE), m_paths.notify,
                   QLatin1String(DBUS_PROPERTIES_INTERFACE), QStringLiteral("PropertiesChanged"),
                   m_sink.get(), SLOT(onPropertiesChanged(QString, QVariantMap, QStringList)))) {
    return fail(QStringLiteral("subscribe_failed"));
  }

  m_notifyCharacteristic = std::make_unique<QDBusInterface>(
      BLUEZ_SERVICE, m_paths.notify, BLUEZ_GATT_CHARACTERISTIC_INTERFACE, bus);
  if (m_notifyCharacteristic->call(QStringLiteral("StartNotify")).type() !=
      QDBusMessage::ReplyMessage) {
    return fail(QStringLiteral("notify_failed"));
  }
  m_writeCharacteristic = std::make_unique<QDBusInterface>(
      BLUEZ_SERVICE, m_paths.write, BLUEZ_GATT_CHARACTERISTIC_INTERFACE, bus);

  m_open = true;
  return true;
}

void BleTransport::close() {
  if (!m_open) {
    return;
  }
  m_open = false;
  stopNotifications();
  m_buffer.clear();

  // Release the link, so the next open starts from a clean connection.
  QDBusInterface deviceInterface(BLUEZ_SERVICE, m_paths.device, BLUEZ_DEVICE_INTERFACE,
                                 QDBusConnection::systemBus());
  deviceInterface.call(QStringLiteral("Disconnect"));
}

bool BleTransport::isOpen() const {
  return m_open;
}

TransportState BleTransport::getState() const {
  return m_open ? TransportState::CONNECTED : TransportState::DISCONNECTED;
}

qint64 BleTransport::write(const QByteArray& data) {
  if (!m_open || !m_writeCharacteristic) {
    return -1;
  }
  // The OpenDIAG firmware takes one command per write. "command" is write-without-response.
  const QString type = m_target.writeWithoutResponse ? QStringLiteral("command")
                                                     : QStringLiteral("request");
  const QDBusMessage reply = m_writeCharacteristic->call(
      QStringLiteral("WriteValue"), data, QVariantMap{{QStringLiteral("type"), type}});
  return reply.type() == QDBusMessage::ReplyMessage ? data.size() : -1;
}

QByteArray BleTransport::read(qint64 maxSize) {
  if (!m_open) {
    return {};
  }
  return m_buffer.take(maxSize);
}

qint64 BleTransport::bytesAvailable() const {
  return m_buffer.size();
}

void BleTransport::flush() {
  // BLE writes are sent when they are made, so there is nothing buffered to flush.
}

bool BleTransport::configure(const QString&, const QVariant&) {
  return false;
}

QVariant BleTransport::getConfiguration(const QString&) const {
  return {};
}

bool BleTransport::waitForData(int timeoutMs) {
  if (!m_open) {
    return false;
  }
  return m_buffer.waitFor(timeoutMs);
}

// Logs the reason, releases whatever open() had set up, and reports failure.
bool BleTransport::fail(const QString& reason) {
  qWarning() << "[BLE] open failed:" << reason << "address" << m_target.address;
  stopNotifications();
  return false;
}

// Waits until BlueZ has resolved the device's services, or the timeout passes.
bool BleTransport::waitForServices(const QString& devicePath) {
  QDBusInterface deviceInterface(BLUEZ_SERVICE, devicePath, BLUEZ_DEVICE_INTERFACE,
                                 QDBusConnection::systemBus());
  QElapsedTimer timer;
  timer.start();
  while (true) {
    if (deviceInterface.property("ServicesResolved").toBool()) {
      return true;
    }
    if (timer.elapsed() >= m_connectTimeoutMs) {
      return false;
    }
    QThread::msleep(kServicesPollMs);
  }
}

void BleTransport::stopNotifications() {
  if (m_notifyCharacteristic) {
    m_notifyCharacteristic->call(QStringLiteral("StopNotify"));
  }
  if (m_sink) {
    QDBusConnection::systemBus().disconnect(
        QLatin1String(BLUEZ_SERVICE), m_paths.notify, QLatin1String(DBUS_PROPERTIES_INTERFACE),
        QStringLiteral("PropertiesChanged"), m_sink.get(),
        SLOT(onPropertiesChanged(QString, QVariantMap, QStringList)));
  }
  if (m_notificationThread) {
    m_notificationThread->quit();
    m_notificationThread->wait();
    // The thread has stopped, so the sink can move back here before it is deleted.
    m_sink->moveToThread(QThread::currentThread());
  }
  m_sink.reset();
  m_notificationThread.reset();
  m_notifyCharacteristic.reset();
  m_writeCharacteristic.reset();
}
