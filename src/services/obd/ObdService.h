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

#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

#include <QString>
#include <QVariantMap>

#include "hal/obd/Elm327Link.h"
#include "hal/obd/ObdMode01.h"

class Transport;

/**
 * @brief Publishes OBD readings from an ELM327 adapter (ADR-0007, first spike)
 *
 * The service owns its transport and runs the poll loop on a worker thread, because one
 * exchange can block for up to the command timeout. It publishes two topics:
 *   - obd/state: "connecting", "connected", "error" or "stopped", with a reason code on error
 *   - obd/pid:   one reading per successful PID read
 *
 * All adapter writes go through Elm327Link, so only allowlisted commands reach the wire.
 */
class ObdService {
 public:
  using Publisher = std::function<void(const QString& topic, const QVariantMap& payload)>;

  /**
   * @param transport Transport to the adapter. The service takes ownership.
   * @param pollIntervalMs Pause between poll rounds, in milliseconds.
   * @param publish Receives every topic. Called from the worker thread.
   */
  ObdService(std::unique_ptr<Transport> transport, int pollIntervalMs, Publisher publish);
  ~ObdService();

  ObdService(const ObdService&) = delete;
  ObdService& operator=(const ObdService&) = delete;

  /**
   * @brief Opens the transport and starts the worker thread
   * @return false if the transport cannot be opened. obd/state "error" is published first.
   */
  bool start();

  /**
   * @brief Stops the worker thread, closes the transport and publishes obd/state "stopped"
   */
  void stop();

 private:
  void run();
  void publishState(const QString& state, const QString& reason);
  void publishReading(const ObdPidInfo& info, double value);

  std::unique_ptr<Transport> m_transport;
  std::unique_ptr<Elm327Link> m_link;
  std::unique_ptr<ObdPidReader> m_reader;
  int m_pollIntervalMs;
  Publisher m_publish;

  std::thread m_thread;
  std::mutex m_mutex;
  std::condition_variable m_wake;
  bool m_stopRequested = false;

  // Last state published, so obd/state is sent only when it changes.
  QString m_lastState;
  QString m_lastReason;
  qint64 m_lastGoodMs = 0;
};

/**
 * @brief Builds and starts the OBD service from core.obd.* configuration
 *
 * Returns nullptr when core.obd.enabled is off. A configuration this spike does not support
 * (anything but adapter "elm327" over transport "usb") is refused with a reason code, and
 * nullptr is returned.
 */
std::unique_ptr<ObdService> startObdServiceFromConfig();
