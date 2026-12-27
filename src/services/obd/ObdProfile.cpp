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

#include "ObdProfile.h"

#include <algorithm>
#include <cmath>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

#include "services/logging/Logger.h"

namespace {

const QStringList kFamilies = {QStringLiteral("elm327"), QStringLiteral("slcan"),
                               QStringLiteral("j2534")};
const QStringList kTransports = {QStringLiteral("usb"), QStringLiteral("bt_spp"),
                                 QStringLiteral("ble"), QStringLiteral("wifi")};
const QStringList kWriteModes = {QStringLiteral("with_response"),
                                 QStringLiteral("without_response")};

const QStringList kTopLevelKeys = {QStringLiteral("id"),        QStringLiteral("family"),
                                   QStringLiteral("transports"), QStringLiteral("ble"),
                                   QStringLiteral("wifi"),       QStringLiteral("init"),
                                   QStringLiteral("allow")};
const QStringList kBleKeys = {QStringLiteral("name_prefix"), QStringLiteral("service_uuid"),
                              QStringLiteral("write_uuid"),  QStringLiteral("notify_uuid"),
                              QStringLiteral("write_mode")};
const QStringList kWifiKeys = {QStringLiteral("host"), QStringLiteral("port")};
const QStringList kInitKeys = {QStringLiteral("echo"), QStringLiteral("linefeeds"),
                               QStringLiteral("timeout_ms")};

const QRegularExpression kProfileId(QStringLiteral("^[a-z0-9-]+$"));
const QRegularExpression kUuid(
    QStringLiteral("^[0-9A-F]{8}-[0-9A-F]{4}-[0-9A-F]{4}-[0-9A-F]{4}-[0-9A-F]{12}$"),
    QRegularExpression::CaseInsensitiveOption);

// The OpenDIAG control characteristic. It switches a link's grammar, so no profile may name
// it as a read or write characteristic (ADR-0006, ADR-0007).
const QString kOpendiagControlUuid = QStringLiteral("6E400004-B5A3-F393-E0A9-E50E24DCCA9E");

constexpr int kMinInitTimeoutMs = 100;
constexpr int kMaxInitTimeoutMs = 10000;
constexpr int kMaxPort = 65535;

ObdProfileResult invalid(const QString& detail) {
  return {false, {}, QStringLiteral("profile_invalid: %1").arg(detail)};
}

// The first key of the object that is not in allowed, or an empty string.
QString unknownKey(const QJsonObject& object, const QStringList& allowed) {
  for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
    if (!allowed.contains(it.key())) {
      return it.key();
    }
  }
  return {};
}

bool isWholeNumberInRange(const QJsonValue& value, int low, int high, int* out) {
  if (!value.isDouble()) {
    return false;
  }
  const double number = value.toDouble();
  if (number != std::floor(number) || number < low || number > high) {
    return false;
  }
  *out = static_cast<int>(number);
  return true;
}

bool isUuid(const QString& uuid) {
  return kUuid.match(uuid).hasMatch();
}

bool isControlUuid(const QString& uuid) {
  return uuid.compare(kOpendiagControlUuid, Qt::CaseInsensitive) == 0;
}

// Reads an optional string. Returns false if the key is present but not a string.
bool optionalString(const QJsonObject& object, const QString& key, QString* out) {
  const QJsonValue value = object.value(key);
  if (value.isUndefined()) {
    return true;
  }
  if (!value.isString()) {
    return false;
  }
  *out = value.toString();
  return true;
}

bool optionalBool(const QJsonObject& object, const QString& key, bool* out) {
  const QJsonValue value = object.value(key);
  if (value.isUndefined()) {
    return true;
  }
  if (!value.isBool()) {
    return false;
  }
  *out = value.toBool();
  return true;
}

// Checks the ble block against the transport list and the denylist. Returns an empty
// string when the block is valid, or the detail for profile_invalid.
QString validateBle(const QJsonObject& ble, ObdBleLayout* layout) {
  if (!unknownKey(ble, kBleKeys).isEmpty()) {
    return QStringLiteral("ble");
  }
  if (!optionalString(ble, QStringLiteral("name_prefix"), &layout->namePrefix)) {
    return QStringLiteral("ble.name_prefix");
  }
  layout->serviceUuid = ble.value(QStringLiteral("service_uuid")).toString();
  layout->writeUuid = ble.value(QStringLiteral("write_uuid")).toString();
  layout->notifyUuid = ble.value(QStringLiteral("notify_uuid")).toString();
  layout->writeMode = ble.value(QStringLiteral("write_mode")).toString();

  if (!isUuid(layout->serviceUuid)) {
    return QStringLiteral("ble.service_uuid");
  }
  if (!isUuid(layout->writeUuid)) {
    return QStringLiteral("ble.write_uuid");
  }
  if (!isUuid(layout->notifyUuid)) {
    return QStringLiteral("ble.notify_uuid");
  }
  if (isControlUuid(layout->writeUuid) || isControlUuid(layout->notifyUuid)) {
    return QStringLiteral("ble.control_characteristic");
  }
  if (!kWriteModes.contains(layout->writeMode)) {
    return QStringLiteral("ble.write_mode");
  }
  return {};
}

// Checks the wifi block. Returns an empty string when valid, or the detail for profile_invalid.
QString validateWifi(const QJsonObject& wifi, ObdWifiLayout* layout) {
  if (!unknownKey(wifi, kWifiKeys).isEmpty()) {
    return QStringLiteral("wifi");
  }
  layout->host = wifi.value(QStringLiteral("host")).toString();
  if (layout->host.isEmpty()) {
    return QStringLiteral("wifi.host");
  }
  if (!isWholeNumberInRange(wifi.value(QStringLiteral("port")), 1, kMaxPort, &layout->port)) {
    return QStringLiteral("wifi.port");
  }
  return {};
}

// Checks the init block. Returns an empty string when valid, or the detail for profile_invalid.
QString validateInit(const QJsonObject& init, ObdInitOptions* options) {
  if (!unknownKey(init, kInitKeys).isEmpty()) {
    return QStringLiteral("init");
  }
  if (!optionalBool(init, QStringLiteral("echo"), &options->echo)) {
    return QStringLiteral("init.echo");
  }
  if (!optionalBool(init, QStringLiteral("linefeeds"), &options->linefeeds)) {
    return QStringLiteral("init.linefeeds");
  }
  const QJsonValue timeout = init.value(QStringLiteral("timeout_ms"));
  if (!timeout.isUndefined() &&
      !isWholeNumberInRange(timeout, kMinInitTimeoutMs, kMaxInitTimeoutMs, &options->timeoutMs)) {
    return QStringLiteral("init.timeout_ms");
  }
  return {};
}

}  // namespace

QList<ObdProfile> builtInObdProfiles();

namespace {

// The built-in profiles are a function-local static so the lookup can return a pointer.
const ObdProfile* findBuiltIn(const QString& id) {
  static const QList<ObdProfile> profiles = builtInObdProfiles();
  const auto it = std::find_if(profiles.cbegin(), profiles.cend(),
                               [&id](const ObdProfile& profile) { return profile.id == id; });
  return it == profiles.cend() ? nullptr : &*it;
}

}  // namespace

QList<ObdProfile> builtInObdProfiles() {
  ObdProfile genericElm327;
  genericElm327.id = QStringLiteral("generic-elm327");
  genericElm327.family = QStringLiteral("elm327");
  genericElm327.transports = {QStringLiteral("usb")};

  // Nordic UART Service on the OpenDIAG firmware (main/transport/ble_uart.c). The app writes
  // without response, and the control characteristic 6E400004 is never named here.
  ObdProfile opendiag;
  opendiag.id = QStringLiteral("opendiag");
  opendiag.family = QStringLiteral("elm327");
  opendiag.transports = {QStringLiteral("usb"), QStringLiteral("ble")};
  opendiag.ble.namePrefix = QStringLiteral("OpenDIAG");
  opendiag.ble.serviceUuid = QStringLiteral("6E400001-B5A3-F393-E0A9-E50E24DCCA9E");
  opendiag.ble.writeUuid = QStringLiteral("6E400002-B5A3-F393-E0A9-E50E24DCCA9E");
  opendiag.ble.notifyUuid = QStringLiteral("6E400003-B5A3-F393-E0A9-E50E24DCCA9E");
  opendiag.ble.writeMode = QStringLiteral("without_response");

  return {genericElm327, opendiag};
}

ObdProfileResult parseObdProfile(const QByteArray& json) {
  QJsonParseError error;
  const QJsonDocument document = QJsonDocument::fromJson(json, &error);
  if (error.error != QJsonParseError::NoError || !document.isObject()) {
    return invalid(QStringLiteral("not_a_json_object"));
  }
  const QJsonObject root = document.object();
  if (const QString key = unknownKey(root, kTopLevelKeys); !key.isEmpty()) {
    return invalid(QStringLiteral("unknown_field %1").arg(key));
  }

  ObdProfile profile;
  profile.id = root.value(QStringLiteral("id")).toString();
  if (!kProfileId.match(profile.id).hasMatch()) {
    return invalid(QStringLiteral("id"));
  }
  if (findBuiltIn(profile.id) != nullptr) {
    return invalid(QStringLiteral("id_reserved"));
  }

  profile.family = root.value(QStringLiteral("family")).toString();
  if (!kFamilies.contains(profile.family)) {
    return invalid(QStringLiteral("family"));
  }

  const QJsonArray transports = root.value(QStringLiteral("transports")).toArray();
  if (transports.isEmpty()) {
    return invalid(QStringLiteral("transports"));
  }
  for (const QJsonValue& value : transports) {
    const QString transport = value.toString();
    if (!kTransports.contains(transport) || profile.transports.contains(transport)) {
      return invalid(QStringLiteral("transports"));
    }
    profile.transports.append(transport);
  }

  // A block is required exactly when its transport is listed, so a stray block is an error.
  const bool usesBle = profile.transports.contains(QStringLiteral("ble"));
  if (usesBle != root.contains(QStringLiteral("ble"))) {
    return invalid(usesBle ? QStringLiteral("ble_missing") : QStringLiteral("ble_unexpected"));
  }
  if (usesBle) {
    const QJsonValue block = root.value(QStringLiteral("ble"));
    const QString detail =
        block.isObject() ? validateBle(block.toObject(), &profile.ble) : QStringLiteral("ble");
    if (!detail.isEmpty()) {
      return invalid(detail);
    }
  }

  const bool usesWifi = profile.transports.contains(QStringLiteral("wifi"));
  if (usesWifi != root.contains(QStringLiteral("wifi"))) {
    return invalid(usesWifi ? QStringLiteral("wifi_missing") : QStringLiteral("wifi_unexpected"));
  }
  if (usesWifi) {
    const QJsonValue block = root.value(QStringLiteral("wifi"));
    const QString detail =
        block.isObject() ? validateWifi(block.toObject(), &profile.wifi) : QStringLiteral("wifi");
    if (!detail.isEmpty()) {
      return invalid(detail);
    }
  }

  if (root.contains(QStringLiteral("init"))) {
    const QJsonValue block = root.value(QStringLiteral("init"));
    const QString detail =
        block.isObject() ? validateInit(block.toObject(), &profile.init) : QStringLiteral("init");
    if (!detail.isEmpty()) {
      return invalid(detail);
    }
  }

  // Extra commands would need the link's read-only allowlist to grow. Until a vendor needs
  // one, any entry is refused, so no profile can widen what core sends.
  if (root.contains(QStringLiteral("allow"))) {
    const QJsonValue allow = root.value(QStringLiteral("allow"));
    if (!allow.isArray() || !allow.toArray().isEmpty()) {
      return invalid(QStringLiteral("allow_not_supported"));
    }
  }

  return {true, profile, QString()};
}

ObdProfileResult loadObdProfileFile(const QString& path) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) {
    return invalid(QStringLiteral("unreadable"));
  }
  return parseObdProfile(file.readAll());
}

ObdProfileResult selectObdProfile(const QString& id, const QString& customDir) {
  if (id.isEmpty() || id == QLatin1String("none")) {
    return {false, {}, QStringLiteral("profile_not_selected")};
  }
  if (const ObdProfile* builtIn = findBuiltIn(id)) {
    return {true, *builtIn, QString()};
  }
  if (customDir.isEmpty()) {
    return {false, {}, QStringLiteral("profile_not_found")};
  }

  ObdProfileResult match{false, {}, QStringLiteral("profile_not_found")};
  bool found = false;
  const QFileInfoList files =
      QDir(customDir).entryInfoList({QStringLiteral("*.json")}, QDir::Files, QDir::Name);
  for (const QFileInfo& file : files) {
    const ObdProfileResult loaded = loadObdProfileFile(file.absoluteFilePath());
    if (!loaded.ok) {
      Logger::instance().warning(QStringLiteral("[OBD] profile skipped: %1 (%2)")
                                     .arg(file.fileName(), loaded.reason));
      if (file.completeBaseName() == id) {
        return loaded;
      }
      continue;
    }
    if (loaded.profile.id != id) {
      continue;
    }
    if (found) {
      return {false, {}, QStringLiteral("profile_duplicate")};
    }
    match = loaded;
    found = true;
  }
  return match;
}
