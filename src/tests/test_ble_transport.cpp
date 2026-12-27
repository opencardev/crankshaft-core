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

#include <thread>

#include <QByteArray>
#include <QDBusObjectPath>
#include <QString>

#include "../hal/transport/BleTransport.h"
#include "../hal/wireless/BlueZDBusTypes.h"

namespace {

const QString kDevicePath = QStringLiteral("/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF");
const QString kServicePath = kDevicePath + QStringLiteral("/service0010");
const QString kWritePath = kServicePath + QStringLiteral("/char0011");
const QString kNotifyPath = kServicePath + QStringLiteral("/char0013");
const QString kServiceUuid = QStringLiteral("6E400001-B5A3-F393-E0A9-E50E24DCCA9E");
const QString kWriteUuid = QStringLiteral("6E400002-B5A3-F393-E0A9-E50E24DCCA9E");
const QString kNotifyUuid = QStringLiteral("6E400003-B5A3-F393-E0A9-E50E24DCCA9E");

BleGattTarget openDiagTarget() {
  return {QStringLiteral("AA:BB:CC:DD:EE:FF"), kServiceUuid, kWriteUuid, kNotifyUuid, true};
}

// A BlueZ object tree: one device, its service, and a write and a notify characteristic.
DBusManagedObjectMap bluezTree() {
  DBusManagedObjectMap objects;
  objects.insert(QDBusObjectPath(kDevicePath),
                 DBusInterfacePropertyMap{{QString::fromLatin1(BLUEZ_DEVICE_INTERFACE),
                                           QVariantMap{{QStringLiteral("Address"),
                                                        QStringLiteral("AA:BB:CC:DD:EE:FF")}}}});
  objects.insert(QDBusObjectPath(kServicePath),
                 DBusInterfacePropertyMap{{QString::fromLatin1(BLUEZ_GATT_SERVICE_INTERFACE),
                                           QVariantMap{{QStringLiteral("UUID"), kServiceUuid}}}});
  objects.insert(QDBusObjectPath(kWritePath),
                 DBusInterfacePropertyMap{{QString::fromLatin1(BLUEZ_GATT_CHARACTERISTIC_INTERFACE),
                                           QVariantMap{{QStringLiteral("UUID"), kWriteUuid}}}});
  objects.insert(QDBusObjectPath(kNotifyPath),
                 DBusInterfacePropertyMap{{QString::fromLatin1(BLUEZ_GATT_CHARACTERISTIC_INTERFACE),
                                           QVariantMap{{QStringLiteral("UUID"), kNotifyUuid}}}});
  return objects;
}

}  // namespace

// Notification buffer

TEST(BleNotificationBufferTest, TakeReturnsUpToTheRequestedBytesInOrder) {
  BleNotificationBuffer buffer;
  buffer.append(QByteArrayLiteral("41"));
  buffer.append(QByteArrayLiteral("0D3C"));

  EXPECT_EQ(buffer.size(), 6);
  EXPECT_EQ(buffer.take(4), QByteArrayLiteral("410D"));
  EXPECT_EQ(buffer.take(0), QByteArrayLiteral("3C"));
  EXPECT_EQ(buffer.size(), 0);
}

TEST(BleNotificationBufferTest, WaitForTimesOutWhenNothingArrives) {
  BleNotificationBuffer buffer;
  EXPECT_FALSE(buffer.waitFor(10));
}

TEST(BleNotificationBufferTest, WaitForWakesWhenBytesArriveFromAnotherThread) {
  BleNotificationBuffer buffer;
  std::thread producer([&buffer] { buffer.append(QByteArrayLiteral("43")); });
  EXPECT_TRUE(buffer.waitFor(2000));
  producer.join();
  EXPECT_EQ(buffer.take(0), QByteArrayLiteral("43"));
}

// Lookup in the BlueZ object tree

TEST(BleLookupTest, DeviceIsFoundByAddressIgnoringCase) {
  EXPECT_EQ(findBleDevicePath(bluezTree(), QStringLiteral("aa:bb:cc:dd:ee:ff")), kDevicePath);
}

TEST(BleLookupTest, AnUnknownAddressIsNotFound) {
  EXPECT_TRUE(findBleDevicePath(bluezTree(), QStringLiteral("00:11:22:33:44:55")).isEmpty());
}

TEST(BleLookupTest, GattPathsAreFoundUnderTheDevice) {
  BleGattPaths paths;
  ASSERT_TRUE(findBleGattPaths(bluezTree(), kDevicePath, openDiagTarget(), &paths));
  EXPECT_EQ(paths.service, kServicePath);
  EXPECT_EQ(paths.write, kWritePath);
  EXPECT_EQ(paths.notify, kNotifyPath);
}

TEST(BleLookupTest, UuidsMatchIgnoringCase) {
  BleGattTarget target = openDiagTarget();
  target.serviceUuid = target.serviceUuid.toLower();
  BleGattPaths paths;
  EXPECT_TRUE(findBleGattPaths(bluezTree(), kDevicePath, target, &paths));
}

TEST(BleLookupTest, AMissingCharacteristicFailsTheLookup) {
  DBusManagedObjectMap objects = bluezTree();
  objects.remove(QDBusObjectPath(kNotifyPath));
  BleGattPaths paths;
  EXPECT_FALSE(findBleGattPaths(objects, kDevicePath, openDiagTarget(), &paths));
}

TEST(BleLookupTest, ACharacteristicOutsideTheServiceIsIgnored) {
  DBusManagedObjectMap objects = bluezTree();
  objects.remove(QDBusObjectPath(kNotifyPath));
  // Same UUID, but under a different service of the same device.
  const QString otherService = kDevicePath + QStringLiteral("/service0020/char0021");
  objects.insert(QDBusObjectPath(otherService),
                 DBusInterfacePropertyMap{{QString::fromLatin1(BLUEZ_GATT_CHARACTERISTIC_INTERFACE),
                                           QVariantMap{{QStringLiteral("UUID"), kNotifyUuid}}}});
  BleGattPaths paths;
  EXPECT_FALSE(findBleGattPaths(objects, kDevicePath, openDiagTarget(), &paths));
}

// Transport state

TEST(BleTransportTest, AClosedTransportRefusesIoAndReportsDisconnected) {
  BleTransport transport(openDiagTarget());

  EXPECT_FALSE(transport.isOpen());
  EXPECT_EQ(transport.getState(), TransportState::DISCONNECTED);
  EXPECT_EQ(transport.write(QByteArrayLiteral("ATZ\r")), -1);
  EXPECT_TRUE(transport.read(0).isEmpty());
  EXPECT_EQ(transport.bytesAvailable(), 0);
  EXPECT_FALSE(transport.waitForData(10));
}

TEST(BleTransportTest, ItHasNoConfigurationKeys) {
  BleTransport transport(openDiagTarget());
  EXPECT_FALSE(transport.configure(QStringLiteral("baudRate"), 38400));
  EXPECT_FALSE(transport.getConfiguration(QStringLiteral("baudRate")).isValid());
}

TEST(BleTransportTest, OpenFailsCleanlyWhenBlueZHasNoSuchDevice) {
  // Without BlueZ, or without this adapter, open must report failure and leave nothing open.
  BleTransport transport(openDiagTarget());
  EXPECT_FALSE(transport.open());
  EXPECT_FALSE(transport.isOpen());
}
