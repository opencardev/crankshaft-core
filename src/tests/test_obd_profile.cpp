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
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>

#include "../services/obd/ObdProfile.h"

namespace {

const QString kServiceUuid = QStringLiteral("0000FFE0-0000-1000-8000-00805F9B34FB");
const QString kWriteUuid = QStringLiteral("0000FFE1-0000-1000-8000-00805F9B34FB");
const QString kNotifyUuid = QStringLiteral("0000FFE2-0000-1000-8000-00805F9B34FB");
const QString kControlUuid = QStringLiteral("6E400004-B5A3-F393-E0A9-E50E24DCCA9E");

QJsonObject bleBlock() {
  return QJsonObject{{"name_prefix", "VEEPEAK"},
                     {"service_uuid", kServiceUuid},
                     {"write_uuid", kWriteUuid},
                     {"notify_uuid", kNotifyUuid},
                     {"write_mode", "without_response"}};
}

QJsonObject validBleProfile() {
  return QJsonObject{{"id", "veepeak-ble"},
                     {"family", "elm327"},
                     {"transports", QJsonArray{"ble"}},
                     {"ble", bleBlock()}};
}

QJsonObject validWifiProfile() {
  return QJsonObject{{"id", "wifi-box"},
                     {"family", "elm327"},
                     {"transports", QJsonArray{"wifi"}},
                     {"wifi", QJsonObject{{"host", "192.168.0.10"}, {"port", 35000}}}};
}

QByteArray toJson(const QJsonObject& object) {
  return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

ObdProfileResult parse(const QJsonObject& object) {
  return parseObdProfile(toJson(object));
}

void expectInvalid(const ObdProfileResult& result, const QString& detail) {
  EXPECT_FALSE(result.ok);
  EXPECT_EQ(result.reason, QStringLiteral("profile_invalid: %1").arg(detail));
}

QJsonObject withBle(const QString& key, const QJsonValue& value) {
  QJsonObject profile = validBleProfile();
  QJsonObject ble = bleBlock();
  ble[key] = value;
  profile["ble"] = ble;
  return profile;
}

QJsonObject withWifi(const QJsonValue& host, const QJsonValue& port) {
  QJsonObject profile = validWifiProfile();
  profile["wifi"] = QJsonObject{{"host", host}, {"port", port}};
  return profile;
}

QJsonObject withInit(const QString& key, const QJsonValue& value) {
  QJsonObject profile = validBleProfile();
  profile["init"] = QJsonObject{{key, value}};
  return profile;
}

bool writeFile(const QDir& dir, const QString& name, const QByteArray& content) {
  QFile file(dir.filePath(name));
  if (!file.open(QIODevice::WriteOnly)) {
    return false;
  }
  return file.write(content) == content.size();
}

QJsonObject customProfile(const QString& id) {
  QJsonObject profile = validBleProfile();
  profile["id"] = id;
  return profile;
}

}  // namespace

TEST(ObdProfileTest, BuiltInGenericElm327IsUsbOnly) {
  const ObdProfileResult result = selectObdProfile(QStringLiteral("generic-elm327"), QString());
  ASSERT_TRUE(result.ok);
  EXPECT_EQ(result.profile.family, QStringLiteral("elm327"));
  EXPECT_EQ(result.profile.transports, QStringList{QStringLiteral("usb")});
}

TEST(ObdProfileTest, BuiltInOpendiagHasUsbAndBleWithoutControlCharacteristic) {
  const ObdProfileResult result = selectObdProfile(QStringLiteral("opendiag"), QString());
  ASSERT_TRUE(result.ok);
  const QStringList expected = {QStringLiteral("usb"), QStringLiteral("ble")};
  EXPECT_EQ(result.profile.transports, expected);
  EXPECT_EQ(result.profile.ble.writeMode, QStringLiteral("without_response"));
  EXPECT_NE(result.profile.ble.writeUuid.toUpper(), kControlUuid);
  EXPECT_NE(result.profile.ble.notifyUuid.toUpper(), kControlUuid);
  EXPECT_NE(result.profile.ble.serviceUuid.toUpper(), kControlUuid);
}

TEST(ObdProfileTest, ValidCustomBleProfileParses) {
  const ObdProfileResult result = parse(validBleProfile());
  ASSERT_TRUE(result.ok) << result.reason.toStdString();
  EXPECT_TRUE(result.reason.isEmpty());
  EXPECT_EQ(result.profile.id, QStringLiteral("veepeak-ble"));
  EXPECT_EQ(result.profile.ble.namePrefix, QStringLiteral("VEEPEAK"));
  EXPECT_EQ(result.profile.ble.serviceUuid, kServiceUuid);
  EXPECT_EQ(result.profile.ble.writeUuid, kWriteUuid);
  EXPECT_EQ(result.profile.ble.notifyUuid, kNotifyUuid);
  EXPECT_EQ(result.profile.ble.writeMode, QStringLiteral("without_response"));
}

TEST(ObdProfileTest, ValidWifiProfileParses) {
  const ObdProfileResult result = parse(validWifiProfile());
  ASSERT_TRUE(result.ok) << result.reason.toStdString();
  EXPECT_EQ(result.profile.wifi.host, QStringLiteral("192.168.0.10"));
  EXPECT_EQ(result.profile.wifi.port, 35000);
}

TEST(ObdProfileTest, BadJsonIsRefused) {
  expectInvalid(parseObdProfile("{not json"), QStringLiteral("not_a_json_object"));
  expectInvalid(parseObdProfile("[1,2]"), QStringLiteral("not_a_json_object"));
}

TEST(ObdProfileTest, UnknownTopLevelFieldIsRefused) {
  QJsonObject profile = validBleProfile();
  profile["colour"] = "red";
  expectInvalid(parse(profile), QStringLiteral("unknown_field colour"));
}

TEST(ObdProfileTest, BadIdIsRefused) {
  QJsonObject profile = validBleProfile();
  profile["id"] = "Upper";
  expectInvalid(parse(profile), QStringLiteral("id"));
  profile["id"] = "has space";
  expectInvalid(parse(profile), QStringLiteral("id"));
  profile["id"] = "";
  expectInvalid(parse(profile), QStringLiteral("id"));
}

TEST(ObdProfileTest, ReservedIdIsRefused) {
  QJsonObject profile = validBleProfile();
  profile["id"] = "opendiag";
  expectInvalid(parse(profile), QStringLiteral("id_reserved"));
  profile["id"] = "generic-elm327";
  expectInvalid(parse(profile), QStringLiteral("id_reserved"));
}

TEST(ObdProfileTest, UnknownFamilyIsRefused) {
  QJsonObject profile = validBleProfile();
  profile["family"] = "stn";
  expectInvalid(parse(profile), QStringLiteral("family"));
}

TEST(ObdProfileTest, TransportListIsValidated) {
  QJsonObject profile = validBleProfile();
  profile["transports"] = QJsonArray{};
  expectInvalid(parse(profile), QStringLiteral("transports"));
  profile["transports"] = QJsonArray{"carrier_pigeon"};
  expectInvalid(parse(profile), QStringLiteral("transports"));
  profile["transports"] = QJsonArray{"ble", "ble"};
  expectInvalid(parse(profile), QStringLiteral("transports"));
}

TEST(ObdProfileTest, BleTransportNeedsBleBlock) {
  QJsonObject profile = validBleProfile();
  profile.remove("ble");
  expectInvalid(parse(profile), QStringLiteral("ble_missing"));
}

TEST(ObdProfileTest, BleBlockNeedsBleTransport) {
  QJsonObject profile = validBleProfile();
  profile["transports"] = QJsonArray{"usb"};
  expectInvalid(parse(profile), QStringLiteral("ble_unexpected"));
}

TEST(ObdProfileTest, BadBleUuidsAreRefused) {
  expectInvalid(parse(withBle("service_uuid", "nope")), QStringLiteral("ble.service_uuid"));
  expectInvalid(parse(withBle("write_uuid", "")), QStringLiteral("ble.write_uuid"));
  expectInvalid(parse(withBle("notify_uuid", "1234")), QStringLiteral("ble.notify_uuid"));
}

TEST(ObdProfileTest, ControlCharacteristicIsRefusedInAnyCase) {
  expectInvalid(parse(withBle("write_uuid", kControlUuid)),
                QStringLiteral("ble.control_characteristic"));
  expectInvalid(parse(withBle("write_uuid", kControlUuid.toLower())),
                QStringLiteral("ble.control_characteristic"));
  expectInvalid(parse(withBle("notify_uuid", kControlUuid)),
                QStringLiteral("ble.control_characteristic"));
  expectInvalid(parse(withBle("notify_uuid", kControlUuid.toLower())),
                QStringLiteral("ble.control_characteristic"));
}

TEST(ObdProfileTest, BadWriteModeIsRefused) {
  expectInvalid(parse(withBle("write_mode", "sometimes")), QStringLiteral("ble.write_mode"));
}

TEST(ObdProfileTest, BadWifiEndpointIsRefused) {
  expectInvalid(parse(withWifi("", 35000)), QStringLiteral("wifi.host"));
  expectInvalid(parse(withWifi("192.168.0.10", 0)), QStringLiteral("wifi.port"));
  expectInvalid(parse(withWifi("192.168.0.10", 70000)), QStringLiteral("wifi.port"));
}

TEST(ObdProfileTest, InitOptionsAreValidated) {
  expectInvalid(parse(withInit("timeout_ms", 5)), QStringLiteral("init.timeout_ms"));
  expectInvalid(parse(withInit("timeout_ms", 20000)), QStringLiteral("init.timeout_ms"));
  expectInvalid(parse(withInit("echo", "yes")), QStringLiteral("init.echo"));

  const ObdProfileResult result = parse(withInit("timeout_ms", 2500));
  ASSERT_TRUE(result.ok) << result.reason.toStdString();
  EXPECT_EQ(result.profile.init.timeoutMs, 2500);
}

TEST(ObdProfileTest, NonEmptyAllowIsRefused) {
  QJsonObject profile = validBleProfile();
  profile["allow"] = QJsonArray{"ATZ"};
  expectInvalid(parse(profile), QStringLiteral("allow_not_supported"));
}

TEST(ObdProfileTest, EmptyAllowIsAccepted) {
  QJsonObject profile = validBleProfile();
  profile["allow"] = QJsonArray{};
  EXPECT_TRUE(parse(profile).ok);
}

TEST(ObdProfileTest, NoneSelectsNothing) {
  const ObdProfileResult result = selectObdProfile(QStringLiteral("none"), QString());
  EXPECT_FALSE(result.ok);
  EXPECT_EQ(result.reason, QStringLiteral("profile_not_selected"));
}

TEST(ObdProfileTest, UnknownIdWithoutDirectoryIsNotFound) {
  const ObdProfileResult result = selectObdProfile(QStringLiteral("missing"), QString());
  EXPECT_FALSE(result.ok);
  EXPECT_EQ(result.reason, QStringLiteral("profile_not_found"));
}

TEST(ObdProfileTest, ValidFileInDirectoryIsFound) {
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  ASSERT_TRUE(writeFile(QDir(dir.path()), "veepeak.json", toJson(validBleProfile())));

  const ObdProfileResult result = selectObdProfile(QStringLiteral("veepeak-ble"), dir.path());
  ASSERT_TRUE(result.ok) << result.reason.toStdString();
  EXPECT_EQ(result.profile.id, QStringLiteral("veepeak-ble"));
}

TEST(ObdProfileTest, UnknownIdInPopulatedDirectoryIsNotFound) {
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  ASSERT_TRUE(writeFile(QDir(dir.path()), "veepeak.json", toJson(validBleProfile())));

  const ObdProfileResult result = selectObdProfile(QStringLiteral("other"), dir.path());
  EXPECT_FALSE(result.ok);
  EXPECT_EQ(result.reason, QStringLiteral("profile_not_found"));
}

TEST(ObdProfileTest, InvalidFileNamedAfterIdIsRefused) {
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  ASSERT_TRUE(writeFile(QDir(dir.path()), "broken.json", "{not json"));

  const ObdProfileResult result = selectObdProfile(QStringLiteral("broken"), dir.path());
  EXPECT_FALSE(result.ok);
  EXPECT_TRUE(result.reason.startsWith(QStringLiteral("profile_invalid")));
}

TEST(ObdProfileTest, DuplicateIdIsRefused) {
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  ASSERT_TRUE(writeFile(QDir(dir.path()), "a.json", toJson(customProfile("twin"))));
  ASSERT_TRUE(writeFile(QDir(dir.path()), "b.json", toJson(customProfile("twin"))));

  const ObdProfileResult result = selectObdProfile(QStringLiteral("twin"), dir.path());
  EXPECT_FALSE(result.ok);
  EXPECT_EQ(result.reason, QStringLiteral("profile_duplicate"));
}

TEST(ObdProfileTest, InvalidFileForAnotherIdIsSkipped) {
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  ASSERT_TRUE(writeFile(QDir(dir.path()), "a-bad.json", "{not json"));
  ASSERT_TRUE(writeFile(QDir(dir.path()), "good.json", toJson(customProfile("good"))));

  const ObdProfileResult result = selectObdProfile(QStringLiteral("good"), dir.path());
  ASSERT_TRUE(result.ok) << result.reason.toStdString();
  EXPECT_EQ(result.profile.id, QStringLiteral("good"));
}
