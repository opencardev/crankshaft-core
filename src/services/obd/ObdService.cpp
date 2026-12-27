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

#include <chrono>

#include <QDateTime>

#include "hal/transport/Transport.h"
#include "hal/transport/UARTTransport.h"
#include "services/config/ConfigService.h"
#include "services/eventbus/EventBus.h"
#include "services/logging/Logger.h"

namespace {

constexpr auto kAdapterFamily = "elm327";
constexpr auto kTransportName = "usb";
constexpr int kDefaultBaudRate = 38400;
constexpr int kDefaultPollIntervalMs = 1000;

}  // namespace

ObdService::ObdService(std::unique_ptr<Transport> transport, int pollIntervalMs, Publisher publish)
    : m_transport(std::move(transport)),
      m_link(std::make_unique<Elm327Link>(m_transport.get())),
      m_reader(std::make_unique<ObdPidReader>(*m_link)),
      m_pollIntervalMs(pollIntervalMs),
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
  m_thread = std::thread([this] { run(); });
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
  if (!m_reader->initialise()) {
    Logger::instance().warning(QStringLiteral("[OBD] adapter initialisation failed"));
    publishState(QStringLiteral("error"), QStringLiteral("adapter_init_failed"));
    return;
  }
  publishState(QStringLiteral("connected"), QString());

  while (true) {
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
      } else {
        Logger::instance().debug(QStringLiteral("[OBD] pid 0x%1 not read: %2")
                                     .arg(static_cast<int>(pid), 2, 16, QLatin1Char('0'))
                                     .arg(value.reason));
        publishState(QStringLiteral("error"), value.reason);
      }
    }

    std::unique_lock<std::mutex> lock(m_mutex);
    if (m_wake.wait_for(lock, std::chrono::milliseconds(m_pollIntervalMs),
                        [this] { return m_stopRequested; })) {
      return;
    }
  }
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

  const QString adapter = config.get(QStringLiteral("core.obd.adapter"), QStringLiteral("none")).toString();
  const QString transport =
      config.get(QStringLiteral("core.obd.transport"), QStringLiteral("none")).toString();
  const QString device = config.get(QStringLiteral("core.obd.device"), QString()).toString();
  if (adapter != QLatin1String(kAdapterFamily) || transport != QLatin1String(kTransportName) ||
      device.isEmpty()) {
    Logger::instance().warning(QStringLiteral("[OBD] not started: unsupported_configuration "
                                              "(adapter=%1, transport=%2)")
                                   .arg(adapter, transport));
    return nullptr;
  }

  auto port = std::make_unique<UARTTransport>(device);
  const int baudRate = config.get(QStringLiteral("core.obd.baud_rate"), kDefaultBaudRate).toInt();
  if (!port->configure(QStringLiteral("baudRate"), baudRate)) {
    Logger::instance().warning(QStringLiteral("[OBD] not started: invalid_baud_rate (%1)")
                                   .arg(baudRate));
    return nullptr;
  }

  const int pollIntervalMs =
      config.get(QStringLiteral("core.obd.poll_interval_ms"), kDefaultPollIntervalMs).toInt();
  if (pollIntervalMs <= 0) {
    Logger::instance().warning(QStringLiteral("[OBD] not started: invalid_poll_interval"));
    return nullptr;
  }

  auto service = std::make_unique<ObdService>(
      std::move(port), pollIntervalMs, [](const QString& topic, const QVariantMap& payload) {
        EventBus::instance().publish(topic, payload);
      });
  if (!service->start()) {
    Logger::instance().warning(QStringLiteral("[OBD] not started: transport_open_failed"));
    return nullptr;
  }
  Logger::instance().info(QStringLiteral("[OBD] service started on %1").arg(device));
  return service;
}
