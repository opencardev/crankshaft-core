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

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>

#include "hal/obd/ObdMode01.h"

/**
 * @brief BLE GATT layout of an adapter (ADR-0007, "Adapter profiles")
 */
struct ObdBleLayout {
  QString namePrefix;  // Empty matches any advertised name
  QString serviceUuid;
  QString writeUuid;
  QString notifyUuid;
  QString writeMode;  // "with_response" or "without_response"
};

/**
 * @brief WiFi endpoint of an adapter
 */
struct ObdWifiLayout {
  QString host;
  int port = 0;
};

/**
 * @brief What differs between adapters, as data
 *
 * A profile names the adapter family and the transports it exposes. Core selects a profile
 * by core.obd.profile and never branches on the vendor in code.
 */
struct ObdProfile {
  QString id;
  QString family;          // elm327, slcan or j2534
  QStringList transports;  // usb, bt_spp, ble or wifi
  ObdBleLayout ble;        // Set when transports contains ble
  ObdWifiLayout wifi;      // Set when transports contains wifi
  ObdInitOptions init;
};

/**
 * @brief A selected or loaded profile, or the reason it was refused
 */
struct ObdProfileResult {
  bool ok = false;
  ObdProfile profile;
  QString reason;  // "profile_invalid: <detail>", "profile_not_found" and so on. Empty when ok.
};

/**
 * @brief Built-in profiles that ship with core: generic-elm327 and opendiag
 */
QList<ObdProfile> builtInObdProfiles();

/**
 * @brief Parses and validates one custom profile
 *
 * Nothing is returned unless every field validates. A file is never applied in part. An
 * allow list with entries is refused, because the link's read-only allowlist is fixed.
 */
ObdProfileResult parseObdProfile(const QByteArray& json);

/**
 * @brief Reads and validates one custom profile file
 */
ObdProfileResult loadObdProfileFile(const QString& path);

/**
 * @brief Selects the profile named by core.obd.profile
 *
 * A built-in id is looked up first. Otherwise every *.json file in customDir is loaded, and
 * the one whose id matches is used. Invalid files are logged with profile_invalid and skipped.
 * An empty or "none" id selects nothing.
 */
ObdProfileResult selectObdProfile(const QString& id, const QString& customDir);
