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
#include <atomic>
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

// A scripted adapter whose link drops: the first failWrites writes fail and close the port,
// as a pulled cable would. Opens are counted in a shared counter, because the service owns
// the transport and the test needs to read the count after the service has run.
class DroppingAdapter : public ScriptedTransport {
 public:
  using OpenCount = std::shared_ptr<std::atomic<int>>;

  DroppingAdapter(int failWrites, const QStringList& replies, OpenCount opens)
      : ScriptedTransport(replies), m_failWrites(failWrites), m_opens(std::move(opens)) {}

  qint64 write(const QByteArray& data) override {
    if (m_failWrites > 0) {
      --m_failWrites;
      close();
      return -1;
    }
    return ScriptedTransport::write(data);
  }

  bool open() override {
    ++*m_opens;
    return ScriptedTransport::open();
  }

 private:
  int m_failWrites;
  DroppingAdapter::OpenCount m_opens;
};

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
      } else if (topic == QLatin1String("obd/dtc/result")) {
        m_dtcResults.append(payload);
      }
    };
  }

  QList<QVariantMap> dtcResults() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_dtcResults;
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

  bool hasStateNamed(const QString& state) const {
    const QList<QVariantMap> all = states();
    return std::any_of(all.begin(), all.end(), [&](const QVariantMap& payload) {
      return payload.value(QStringLiteral("state")).toString() == state;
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
  QList<QVariantMap> m_dtcResults;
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

ObdServiceOptions testOptions() {
  ObdServiceOptions options;
  options.pollIntervalMs = kPollIntervalMs;
  options.init.timeoutMs = 100;
  return options;
}

}  // namespace

TEST(ObdServiceTest, PublishesStateAndReadingsWhileRunning) {
  PseudoTerminal terminal;
  ASSERT_TRUE(terminal.valid());
  FakeAdapter adapter(terminal.masterFd(), carAdapterReplies());
  Captured captured;

  ObdService service(std::make_unique<UARTTransport>(terminal.slavePath()), testOptions(),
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

  ObdService service(std::make_unique<UARTTransport>(terminal.slavePath()), testOptions(),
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
                     testOptions(), captured.publisher());

  EXPECT_FALSE(service.start());
  EXPECT_TRUE(captured.hasState(QStringLiteral("error"), QStringLiteral("transport_open_failed")));
  EXPECT_TRUE(captured.readings().isEmpty());
}

TEST(ObdServiceTest, ALostLinkReconnectsAndReadingsResume) {
  // The first write (ATZ) drops the link. The replies then cover one reconnect: five setup
  // commands and a speed reading.
  auto opens = std::make_shared<std::atomic<int>>(0);
  Captured captured;
  ObdServiceOptions options = testOptions();
  options.reconnectBackoffMs = 1;
  ObdService service(std::make_unique<DroppingAdapter>(
                         1,
                         QStringList{QStringLiteral("ELM327 v2.3\r\r>"), QStringLiteral("OK\r\r>"),
                                     QStringLiteral("OK\r\r>"), QStringLiteral("OK\r\r>"),
                                     QStringLiteral("OK\r\r>"), QStringLiteral("410D3C\r\r>")},
                         opens),
                     options, captured.publisher());
  ASSERT_TRUE(service.start());
  ASSERT_TRUE(waitUntil([&captured] { return captured.hasReading(QStringLiteral("vehicle_speed")); },
                        kWaitMs));
  service.stop();

  EXPECT_TRUE(captured.hasStateNamed(QStringLiteral("reconnecting")));
  EXPECT_EQ(opens->load(), 2);  // The start, then one reconnect
  EXPECT_FALSE(captured.hasState(QStringLiteral("error"), QStringLiteral("reconnect_exhausted")));
}

TEST(ObdServiceTest, ReconnectStopsAfterTheConfiguredAttempts) {
  auto opens = std::make_shared<std::atomic<int>>(0);
  Captured captured;
  ObdServiceOptions options = testOptions();
  options.reconnectMaxAttempts = 3;
  options.reconnectBackoffMs = 1;
  ObdService service(std::make_unique<DroppingAdapter>(1000, QStringList(), opens), options,
                     captured.publisher());
  ASSERT_TRUE(service.start());
  ASSERT_TRUE(waitUntil(
      [&captured] {
        return captured.hasState(QStringLiteral("error"), QStringLiteral("reconnect_exhausted"));
      },
      kWaitMs));
  service.stop();

  EXPECT_EQ(opens->load(), 1 + 3);  // The start, then three attempts
  EXPECT_TRUE(captured.readings().isEmpty());
}

TEST(ObdServiceTest, ZeroReconnectAttemptsMakesALostLinkTerminal) {
  auto opens = std::make_shared<std::atomic<int>>(0);
  Captured captured;
  ObdServiceOptions options = testOptions();
  options.reconnectMaxAttempts = 0;
  ObdService service(std::make_unique<DroppingAdapter>(1000, QStringList(), opens), options,
                     captured.publisher());
  ASSERT_TRUE(service.start());
  ASSERT_TRUE(waitUntil(
      [&captured] {
        return captured.hasState(QStringLiteral("error"), QStringLiteral("reconnect_exhausted"));
      },
      kWaitMs));
  service.stop();

  EXPECT_EQ(opens->load(), 1);
}

TEST(ObdServiceTest, ReadingsAreStaleOnceTheLastGoodOneIsOld) {
  // One good speed reading, then the adapter goes quiet.
  auto opens = std::make_shared<std::atomic<int>>(0);
  Captured captured;
  ObdServiceOptions options = testOptions();
  options.staleAfterMs = 100;
  ObdService service(std::make_unique<DroppingAdapter>(
                         0,
                         QStringList{QStringLiteral("ELM327 v2.3\r\r>"), QStringLiteral("OK\r\r>"),
                                     QStringLiteral("OK\r\r>"), QStringLiteral("OK\r\r>"),
                                     QStringLiteral("OK\r\r>"), QStringLiteral("410D3C\r\r>")},
                         opens),
                     options, captured.publisher());
  ASSERT_TRUE(service.start());
  ASSERT_TRUE(waitUntil(
      [&captured] {
        return captured.hasState(QStringLiteral("stale"), QStringLiteral("no_fresh_reading"));
      },
      kWaitMs));
  service.stop();

  // Only the one good reading was published. Nothing older is presented as current.
  EXPECT_EQ(captured.readings().size(), 1);
}

TEST(ObdServiceDtcTest, ARequestBeforeStartIsRefused) {
  Captured captured;
  ObdService service(std::make_unique<UARTTransport>(QStringLiteral("/dev/crankshaft-no-such-port")),
                     testOptions(), captured.publisher());

  EXPECT_FALSE(service.requestDtcs(DtcKind::Stored));
  EXPECT_TRUE(captured.dtcResults().isEmpty());
}

TEST(ObdServiceDtcTest, AStoredReadIsPublishedFromTheWorker) {
  PseudoTerminal terminal;
  ASSERT_TRUE(terminal.valid());
  QMap<QString, QString> replies = carAdapterReplies();
  replies.insert(QStringLiteral("03"), QStringLiteral("4301330000"));
  FakeAdapter adapter(terminal.masterFd(), replies);
  Captured captured;

  ObdService service(std::make_unique<UARTTransport>(terminal.slavePath()), testOptions(),
                     captured.publisher());
  ASSERT_TRUE(service.start());
  ASSERT_TRUE(service.requestDtcs(DtcKind::Stored));
  ASSERT_TRUE(waitUntil([&captured] { return !captured.dtcResults().isEmpty(); }, kWaitMs));
  service.stop();
  adapter.stop();

  const QVariantMap result = captured.dtcResults().first();
  EXPECT_EQ(result.value(QStringLiteral("kind")).toString(), QStringLiteral("stored"));
  EXPECT_EQ(result.value(QStringLiteral("codes")).toStringList(),
            QStringList({QStringLiteral("P0133")}));
  EXPECT_EQ(result.value(QStringLiteral("count")).toInt(), 1);
  EXPECT_TRUE(result.value(QStringLiteral("reason")).toString().isEmpty());
}

TEST(ObdServiceDtcTest, AFailedReadIsPublishedWithAReason) {
  PseudoTerminal terminal;
  ASSERT_TRUE(terminal.valid());
  FakeAdapter adapter(terminal.masterFd(), carAdapterReplies());  // No reply for 07: "?"
  Captured captured;

  ObdService service(std::make_unique<UARTTransport>(terminal.slavePath()), testOptions(),
                     captured.publisher());
  ASSERT_TRUE(service.start());
  ASSERT_TRUE(service.requestDtcs(DtcKind::Pending));
  ASSERT_TRUE(waitUntil([&captured] { return !captured.dtcResults().isEmpty(); }, kWaitMs));
  service.stop();
  adapter.stop();

  const QVariantMap result = captured.dtcResults().first();
  EXPECT_EQ(result.value(QStringLiteral("kind")).toString(), QStringLiteral("pending"));
  EXPECT_FALSE(result.value(QStringLiteral("reason")).toString().isEmpty());
}

TEST(ObdServiceDtcTest, ARequestAfterStopIsRefused) {
  PseudoTerminal terminal;
  ASSERT_TRUE(terminal.valid());
  FakeAdapter adapter(terminal.masterFd(), carAdapterReplies());
  Captured captured;

  ObdService service(std::make_unique<UARTTransport>(terminal.slavePath()), testOptions(),
                     captured.publisher());
  ASSERT_TRUE(service.start());
  service.stop();
  adapter.stop();

  EXPECT_FALSE(service.requestDtcs(DtcKind::Stored));
}

TEST(ObdServiceConfigTest, DisabledByDefault) {
  ConfigService::instance().set(QStringLiteral("core.obd.enabled"), false);
  EXPECT_EQ(startObdServiceFromConfig().get(), nullptr);
}

TEST(ObdServiceConfigTest, EnabledWithoutAProfileIsRefused) {
  ConfigService& config = ConfigService::instance();
  config.set(QStringLiteral("core.obd.enabled"), true);
  config.set(QStringLiteral("core.obd.profile"), QStringLiteral("none"));
  config.set(QStringLiteral("core.obd.adapter"), QStringLiteral("elm327"));
  config.set(QStringLiteral("core.obd.transport"), QStringLiteral("usb"));
  config.set(QStringLiteral("core.obd.device"), QStringLiteral("/dev/ttyUSB0"));
  EXPECT_EQ(startObdServiceFromConfig().get(), nullptr);

  config.set(QStringLiteral("core.obd.profile"), QStringLiteral("no-such-profile"));
  EXPECT_EQ(startObdServiceFromConfig().get(), nullptr);

  config.set(QStringLiteral("core.obd.enabled"), false);
}

TEST(ObdServiceConfigTest, AnAdapterOrTransportThatDisagreesWithTheProfileIsRefused) {
  ConfigService& config = ConfigService::instance();
  config.set(QStringLiteral("core.obd.enabled"), true);
  config.set(QStringLiteral("core.obd.profile"), QStringLiteral("generic-elm327"));
  config.set(QStringLiteral("core.obd.device"), QStringLiteral("/dev/ttyUSB0"));

  config.set(QStringLiteral("core.obd.adapter"), QStringLiteral("slcan"));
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
  config.set(QStringLiteral("core.obd.profile"), QStringLiteral("generic-elm327"));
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
