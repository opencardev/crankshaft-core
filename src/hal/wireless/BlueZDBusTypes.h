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

#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QMap>
#include <QVariantMap>

// BlueZ names shared by the Bluetooth HAL and the BLE transport.
inline constexpr const char* BLUEZ_SERVICE = "org.bluez";
inline constexpr const char* BLUEZ_ADAPTER_INTERFACE = "org.bluez.Adapter1";
inline constexpr const char* BLUEZ_DEVICE_INTERFACE = "org.bluez.Device1";
inline constexpr const char* BLUEZ_GATT_SERVICE_INTERFACE = "org.bluez.GattService1";
inline constexpr const char* BLUEZ_GATT_CHARACTERISTIC_INTERFACE =
    "org.bluez.GattCharacteristic1";
inline constexpr const char* DBUS_PROPERTIES_INTERFACE = "org.freedesktop.DBus.Properties";
inline constexpr const char* DBUS_OBJECT_MANAGER_INTERFACE = "org.freedesktop.DBus.ObjectManager";

// The reply to ObjectManager.GetManagedObjects: object path -> interface -> properties.
using DBusInterfacePropertyMap = QMap<QString, QVariantMap>;
using DBusManagedObjectMap = QMap<QDBusObjectPath, DBusInterfacePropertyMap>;

// Registers the managed-object types with Qt's D-Bus layer. Needed before any reply of that
// type is read. Safe to call more than once.
inline void registerBlueZDBusTypes() {
  qDBusRegisterMetaType<DBusInterfacePropertyMap>();
  qDBusRegisterMetaType<DBusManagedObjectMap>();
}
