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

#include <algorithm>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

#include <QList>
#include <QString>
#include <QVariantMap>

#include "../hal/transport/UARTTransport.h"
#include "../services/config/ConfigService.h"
#include "../services/obd/ObdService.h"
#include "TestSupport.h"

namespace {

constexpr int kPollIntervalMs = 20;
constexpr int kWaitMs = 3000;

// Collects everything a service publishes. The worker thread calls the publisher, so every
// access is locked.
class Captured {
 public:
  ObdService::Publisher publisher() {
    return [this](const QString& topic, const QVariantMap& payload) {
      std::lock_guard<std::mutex> lock(m_mutex);
      if (topic == QLatin1String("obd/state")) {
        m_states.append(payload);
      } else if (topic == QLatin1String("obd/pid")) {
        m_readings.append(payload);
      }
    };
  }

  QList<QVariantMap> states() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_states;
  }

  QList<QVariantMap> readings() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_readings;
  }

  bool hasState(const QString& state, const QString& reason) const {
    const QList<QVariantMap> all = states();
    return std::any_of(all.begin(), all.end(), [&](const QVariantMap& payload) {
      return payload.value(QStringLiteral("state")).toString() == state &&
             payload.value(QStringLiteral("reason")).toString() == reason;
    });
  }

  bool hasReading(const QString& name) const {
    const QList<QVariantMap> all = readings();
    return std::any_of(all.begin(), all.end(), [&](const QVariantMap& payload) {
      return payload.value(QStringLiteral("name")).toString() == name;
    });
  }

 private:
  mutable std::mutex m_mutex;
  QList<QVariantMap> m_states;
  QList<QVariantMap> m_readings;
};

bool waitUntil(const std::function<bool()>& done, int timeoutMs) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  while (!done()) {
    if (std::chrono::steady_clock::now() > deadline) {
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return true;
}

QVariantMap readingNamed(const QList<QVariantMap>& readings, const QString& name) {
  const auto found = std::find_if(readings.begin(), readings.end(), [&](const QVariantMap& payload) {
    return payload.value(QStringLiteral("name")).toString() == name;
  });
  return found == readings.end() ? QVariantMap() : *found;
}

}  // namespace

TEST(ObdServiceTest, PublishesStateAndReadingsWhileRunning) {
  PseudoTerminal terminal;
  ASSERT_TRUE(terminal.valid());
  FakeAdapter adapter(terminal.masterFd(), carAdapterReplies());
  Captured captured;

  ObdService service(std::make_unique<UARTTransport>(terminal.slavePath()), kPollIntervalMs,
                     captured.publisher());
  ASSERT_TRUE(service.start());
  ASSERT_TRUE(waitUntil(
      [&captured] {
        return captured.hasReading(QStringLiteral("vehicle_speed")) &&
               captured.hasReading(QStringLiteral("control_module_voltage"));
      },
      kWaitMs));
  service.stop();
  adapter.stop();

  const QList<QVariantMap> readings = captured.readings();
  const QVariantMap speed = readingNamed(readings, QStringLiteral("vehicle_speed"));
  EXPECT_EQ(speed.value(QStringLiteral("pid")).toInt(), kPidVehicleSpeed);
  EXPECT_DOUBLE_EQ(speed.value(QStringLiteral("value")).toDouble(), 60.0);
  EXPECT_EQ(speed.value(QStringLiteral("unit")).toString(), QStringLiteral("km/h"));

  const QVariantMap voltage = readingNamed(readings, QStringLiteral("control_module_voltage"));
  EXPECT_NEAR(voltage.value(QStringLiteral("value")).toDouble(), 15.0, 1e-9);
  EXPECT_EQ(voltage.value(QStringLiteral("unit")).toString(), QStringLiteral("V"));

  const QList<QVariantMap> states = captured.states();
  ASSERT_FALSE(states.isEmpty());
  EXPECT_EQ(states.first().value(QStringLiteral("state")).toString(),
            QStringLiteral("connecting"));
  EXPECT_TRUE(captured.hasState(QStringLiteral("connected"), QString()));
  EXPECT_EQ(states.last().value(QStringLiteral("state")).toString(), QStringLiteral("stopped"));
  EXPECT_EQ(states.last().value(QStringLiteral("adapter")).toString(), QStringLiteral("elm327"));
  EXPECT_EQ(states.last().value(QStringLiteral("transport")).toString(), QStringLiteral("usb"));
}

TEST(ObdServiceTest, AnAdapterThatDoesNotInitialiseIsAnErrorState) {
  PseudoTerminal terminal;
  ASSERT_TRUE(terminal.valid());
  FakeAdapter adapter(terminal.masterFd(), {});  // Every command gets "?"
  Captured captured;

  ObdService service(std::make_unique<UARTTransport>(terminal.slavePath()), kPollIntervalMs,
                     captured.publisher());
  ASSERT_TRUE(service.start());
  ASSERT_TRUE(waitUntil(
      [&captured] {
        return captured.hasState(QStringLiteral("error"), QStringLiteral("adapter_init_failed"));
      },
      kWaitMs));
  service.stop();
  adapter.stop();

  EXPECT_TRUE(captured.readings().isEmpty());
}

TEST(ObdServiceTest, AMissingPortFailsToStartWithAnErrorState) {
  Captured captured;
  ObdService service(std::make_unique<UARTTransport>(QStringLiteral("/dev/crankshaft-no-such-port")),
                     kPollIntervalMs, captured.publisher());

  EXPECT_FALSE(service.start());
  EXPECT_TRUE(captured.hasState(QStringLiteral("error"), QStringLiteral("transport_open_failed")));
  EXPECT_TRUE(captured.readings().isEmpty());
}

TEST(ObdServiceConfigTest, DisabledByDefault) {
  ConfigService::instance().set(QStringLiteral("core.obd.enabled"), false);
  EXPECT_EQ(startObdServiceFromConfig().get(), nullptr);
}

TEST(ObdServiceConfigTest, AnUnsupportedAdapterOrTransportIsRefused) {
  ConfigService& config = ConfigService::instance();
  config.set(QStringLiteral("core.obd.enabled"), true);
  config.set(QStringLiteral("core.obd.device"), QStringLiteral("/dev/ttyUSB0"));

  config.set(QStringLiteral("core.obd.adapter"), QStringLiteral("opendiag"));
  config.set(QStringLiteral("core.obd.transport"), QStringLiteral("usb"));
  EXPECT_EQ(startObdServiceFromConfig().get(), nullptr);

  config.set(QStringLiteral("core.obd.adapter"), QStringLiteral("elm327"));
  config.set(QStringLiteral("core.obd.transport"), QStringLiteral("ble"));
  EXPECT_EQ(startObdServiceFromConfig().get(), nullptr);

  config.set(QStringLiteral("core.obd.enabled"), false);
}

TEST(ObdServiceConfigTest, AnElm327OverUsbStartsFromConfig) {
  PseudoTerminal terminal;
  ASSERT_TRUE(terminal.valid());
  FakeAdapter adapter(terminal.masterFd(), carAdapterReplies());

  ConfigService& config = ConfigService::instance();
  config.set(QStringLiteral("core.obd.enabled"), true);
  config.set(QStringLiteral("core.obd.adapter"), QStringLiteral("elm327"));
  config.set(QStringLiteral("core.obd.transport"), QStringLiteral("usb"));
  config.set(QStringLiteral("core.obd.device"), terminal.slavePath());
  config.set(QStringLiteral("core.obd.baud_rate"), 38400);
  config.set(QStringLiteral("core.obd.poll_interval_ms"), kPollIntervalMs);

  {
    std::unique_ptr<ObdService> service = startObdServiceFromConfig();
    ASSERT_NE(service.get(), nullptr);
  }
  adapter.stop();

  config.set(QStringLiteral("core.obd.enabled"), false);
}
