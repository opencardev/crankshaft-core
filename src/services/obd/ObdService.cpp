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

#include "ObdService.h"

#include <algorithm>
#include <chrono>

#include <QDateTime>

#include "hal/transport/BleTransport.h"
#include "hal/transport/Transport.h"
#include "hal/transport/UARTTransport.h"
#include "services/config/ConfigService.h"
#include "services/eventbus/EventBus.h"
#include "services/logging/Logger.h"
#include "services/obd/ObdProfile.h"

namespace {

constexpr auto kAdapterFamily = "elm327";
constexpr auto kTransportName = "usb";
constexpr auto kBleTransportName = "ble";
constexpr int kDefaultBaudRate = 38400;
constexpr int kDefaultPollIntervalMs = 1000;
constexpr int kDefaultStaleAfterMs = 5000;
constexpr int kDefaultReconnectMaxAttempts = 5;
constexpr int kMaxBackoffMs = 8000;

std::unique_ptr<ObdService> refuseStart(const QString& reason) {
  Logger::instance().warning(QStringLiteral("[OBD] not started: %1").arg(reason));
  return nullptr;
}

}  // namespace

ObdService::ObdService(std::unique_ptr<Transport> transport, ObdServiceOptions options,
                       Publisher publish)
    : m_transport(std::move(transport)),
      m_link(std::make_unique<Elm327Link>(m_transport.get())),
      m_reader(std::make_unique<ObdPidReader>(*m_link, options.init)),
      m_options(options),
      m_publish(std::move(publish)) {}

ObdService::~ObdService() {
  stop();
}

bool ObdService::start() {
  if (m_thread.joinable()) {
    return true;
  }
  if (!m_transport->open()) {
    publishState(QStringLiteral("error"), QStringLiteral("transport_open_failed"));
    return false;
  }
  publishState(QStringLiteral("connecting"), QString());
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_running = true;
  }
  m_thread = std::thread([this] { run(); });
  return true;
}

bool ObdService::requestDtcs(DtcKind kind) {
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_running || m_stopRequested) {
      return false;
    }
    m_dtcRequests.push_back(kind);
  }
  m_wake.notify_all();
  return true;
}

void ObdService::stop() {
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_stopRequested = true;
  }
  m_wake.notify_all();
  if (m_thread.joinable()) {
    m_thread.join();
  }
  if (m_transport->isOpen()) {
    m_transport->close();
    publishState(QStringLiteral("stopped"), QString());
  }
}

void ObdService::run() {
  serveUntilStopped();

  // Requests that arrive after the worker ends get a result, so no request is dropped.
  std::deque<DtcKind> pending;
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_running = false;
    pending.swap(m_dtcRequests);
  }
  for (const DtcKind kind : pending) {
    m_publish(QStringLiteral("obd/dtc/result"),
              obdDtcResultPayload(dtcKindName(kind), {}, QStringLiteral("obd_not_running")));
  }
}

void ObdService::serveUntilStopped() {
  if (!bringUp()) {
    return;
  }

  while (true) {
    if (!serveDtcRequests()) {
      return;
    }

    for (const quint8 pid : obdSpikePids()) {
      {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stopRequested) {
          return;
        }
      }

      const ObdPidValue value = m_reader->read(pid);
      if (value.ok) {
        m_lastGoodMs = QDateTime::currentMSecsSinceEpoch();
        publishReading(*obdPidInfo(pid), value.value);
        publishState(QStringLiteral("connected"), QString());
      } else if (value.linkLost) {
        if (!reconnect(value.reason)) {
          return;
        }
      } else {
        Logger::instance().debug(QStringLiteral("[OBD] pid 0x%1 not read: %2")
                                     .arg(static_cast<int>(pid), 2, 16, QLatin1Char('0'))
                                     .arg(value.reason));
        publishState(QStringLiteral("error"), value.reason);
      }
    }

    // A reading older than the window is not presented as current. Readings stop being
    // published until a new one succeeds.
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_lastGoodMs > 0 && now - m_lastGoodMs > m_options.staleAfterMs) {
      publishState(QStringLiteral("stale"), QStringLiteral("no_fresh_reading"));
    }

    if (!waitFor(m_options.pollIntervalMs, true)) {
      return;
    }
  }
}

// Runs the queued trouble-code reads on the worker, so the link is used by one thread only.
// Returns false when the worker must end: a stop was requested, or the link was lost and the
// reconnect attempts ran out.
bool ObdService::serveDtcRequests() {
  std::deque<DtcKind> pending;
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    pending.swap(m_dtcRequests);
  }
  for (const DtcKind kind : pending) {
    const ObdDtcResult result = m_reader->readDtcs(kind);
    if (result.ok) {
      m_publish(QStringLiteral("obd/dtc/result"),
                obdDtcResultPayload(dtcKindName(kind), result.codes, QString()));
      continue;
    }
    m_publish(QStringLiteral("obd/dtc/result"),
              obdDtcResultPayload(dtcKindName(kind), {}, result.reason));
    if (result.linkLost && !reconnect(result.reason)) {
      return false;
    }
  }
  return true;
}

// Initialises the adapter. A lost link is retried, and any other failure is terminal: an
// adapter that answers with an error will not start working on a later attempt.
bool ObdService::bringUp() {
  const ObdCommandStatus status = m_reader->initialise();
  if (status.ok) {
    publishState(QStringLiteral("connected"), QString());
    return true;
  }
  if (status.linkLost) {
    return reconnect(status.reason);
  }
  Logger::instance().warning(
      QStringLiteral("[OBD] adapter initialisation failed: %1").arg(status.reason));
  publishState(QStringLiteral("error"), QStringLiteral("adapter_init_failed"));
  return false;
}

// Closes and reopens the transport, then initialises the adapter again. Attempts are bounded
// by reconnect_max_attempts and spaced by a backoff that doubles up to kMaxBackoffMs. Returns
// false when the attempts run out or a stop is requested.
bool ObdService::reconnect(const QString& reason) {
  for (int attempt = 1; attempt <= m_options.reconnectMaxAttempts; ++attempt) {
    publishState(QStringLiteral("reconnecting"), reason);

    qint64 delayMs = m_options.reconnectBackoffMs;
    for (int doubling = 1; doubling < attempt && delayMs < kMaxBackoffMs; ++doubling) {
      delayMs *= 2;
    }
    if (!waitFor(static_cast<int>(std::min<qint64>(delayMs, kMaxBackoffMs)), false)) {
      return false;
    }

    m_transport->close();
    QString attemptReason = QStringLiteral("transport_open_failed");
    if (m_transport->open()) {
      const ObdCommandStatus status = m_reader->initialise();
      if (status.ok) {
        publishState(QStringLiteral("connected"), QString());
        return true;
      }
      attemptReason = status.reason;
    }
    Logger::instance().warning(QStringLiteral("[OBD] reconnect attempt %1 of %2 failed: %3")
                                   .arg(attempt)
                                   .arg(m_options.reconnectMaxAttempts)
                                   .arg(attemptReason));
  }

  Logger::instance().warning(QStringLiteral("[OBD] reconnect_exhausted after %1 attempts")
                                 .arg(m_options.reconnectMaxAttempts));
  publishState(QStringLiteral("error"), QStringLiteral("reconnect_exhausted"));
  return false;
}

// Sleeps for delayMs. It ends early on a stop, or on a queued trouble-code read when
// wakeForRequests is set. Returns false if a stop was requested.
bool ObdService::waitFor(int delayMs, bool wakeForRequests) {
  std::unique_lock<std::mutex> lock(m_mutex);
  m_wake.wait_for(lock, std::chrono::milliseconds(delayMs), [this, wakeForRequests] {
    return m_stopRequested || (wakeForRequests && !m_dtcRequests.empty());
  });
  return !m_stopRequested;
}

QVariantMap obdDtcResultPayload(const QString& kindName, const QStringList& codes,
                                const QString& reason) {
  QVariantMap payload;
  payload.insert(QStringLiteral("kind"), kindName);
  payload.insert(QStringLiteral("codes"), codes);
  payload.insert(QStringLiteral("count"), static_cast<int>(codes.size()));
  payload.insert(QStringLiteral("reason"), reason);
  payload.insert(QStringLiteral("timestampMs"), QDateTime::currentMSecsSinceEpoch());
  return payload;
}

void ObdService::publishState(const QString& state, const QString& reason) {
  if (state == m_lastState && reason == m_lastReason) {
    return;
  }
  m_lastState = state;
  m_lastReason = reason;

  QVariantMap payload;
  payload.insert(QStringLiteral("state"), state);
  payload.insert(QStringLiteral("adapter"), QString::fromLatin1(kAdapterFamily));
  payload.insert(QStringLiteral("transport"), QString::fromLatin1(kTransportName));
  payload.insert(QStringLiteral("reason"), reason);
  payload.insert(QStringLiteral("lastGoodMs"), m_lastGoodMs);
  m_publish(QStringLiteral("obd/state"), payload);
}

void ObdService::publishReading(const ObdPidInfo& info, double value) {
  QVariantMap payload;
  payload.insert(QStringLiteral("pid"), info.pid);
  payload.insert(QStringLiteral("name"), info.name);
  payload.insert(QStringLiteral("value"), value);
  payload.insert(QStringLiteral("unit"), info.unit);
  payload.insert(QStringLiteral("timestampMs"), m_lastGoodMs);
  m_publish(QStringLiteral("obd/pid"), payload);
}

std::unique_ptr<ObdService> startObdServiceFromConfig() {
  auto& config = ConfigService::instance();
  if (!config.get(QStringLiteral("core.obd.enabled"), false).toBool()) {
    return nullptr;
  }

  const ObdProfileResult selected = selectObdProfile(
      config.get(QStringLiteral("core.obd.profile"), QStringLiteral("none")).toString(),
      config.get(QStringLiteral("core.obd.custom_profiles_dir"), QString()).toString());
  if (!selected.ok) {
    return refuseStart(selected.reason);
  }

  const QString adapter =
      config.get(QStringLiteral("core.obd.adapter"), QStringLiteral("none")).toString();
  const QString transport =
      config.get(QStringLiteral("core.obd.transport"), QStringLiteral("none")).toString();
  const QString device = config.get(QStringLiteral("core.obd.device"), QString()).toString();
  if (selected.profile.family != adapter) {
    return refuseStart(QStringLiteral("adapter_mismatch (profile %1 is %2)")
                           .arg(selected.profile.id, selected.profile.family));
  }
  if (!selected.profile.transports.contains(transport)) {
    return refuseStart(QStringLiteral("transport_mismatch (profile %1 has no %2)")
                           .arg(selected.profile.id, transport));
  }
  if (adapter != QLatin1String(kAdapterFamily)) {
    return refuseStart(QStringLiteral("family_not_implemented (%1)").arg(adapter));
  }
  if (device.isEmpty()) {
    return refuseStart(QStringLiteral("device_missing"));
  }

  ObdServiceOptions options;
  options.init = selected.profile.init;
  options.pollIntervalMs =
      config.get(QStringLiteral("core.obd.poll_interval_ms"), kDefaultPollIntervalMs).toInt();
  options.staleAfterMs =
      config.get(QStringLiteral("core.obd.stale_after_ms"), kDefaultStaleAfterMs).toInt();
  options.reconnectMaxAttempts =
      config.get(QStringLiteral("core.obd.reconnect_max_attempts"), kDefaultReconnectMaxAttempts)
          .toInt();
  if (options.pollIntervalMs <= 0 || options.staleAfterMs <= 0 ||
      options.reconnectMaxAttempts < 0) {
    return refuseStart(QStringLiteral("invalid_timing"));
  }

  std::unique_ptr<Transport> port;
  if (transport == QLatin1String(kTransportName)) {
    auto uart = std::make_unique<UARTTransport>(device);
    const int baudRate = config.get(QStringLiteral("core.obd.baud_rate"), kDefaultBaudRate).toInt();
    if (!uart->configure(QStringLiteral("baudRate"), baudRate)) {
      return refuseStart(QStringLiteral("invalid_baud_rate (%1)").arg(baudRate));
    }
    port = std::move(uart);
  } else if (transport == QLatin1String(kBleTransportName)) {
    // The device is the BLE address. The GATT UUIDs and write mode come from the profile.
    const ObdBleLayout& ble = selected.profile.ble;
    port = std::make_unique<BleTransport>(
        BleGattTarget{device, ble.serviceUuid, ble.writeUuid, ble.notifyUuid,
                      ble.writeMode == QLatin1String("without_response")});
  } else {
    return refuseStart(QStringLiteral("transport_not_implemented (%1)").arg(transport));
  }

  auto service = std::make_unique<ObdService>(
      std::move(port), options, [](const QString& topic, const QVariantMap& payload) {
        EventBus::instance().publish(topic, payload);
      });
  if (!service->start()) {
    return refuseStart(QStringLiteral("transport_open_failed"));
  }
  Logger::instance().info(QStringLiteral("[OBD] service started on %1 (profile %2)")
                              .arg(device, selected.profile.id));
  return service;
}
