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

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

#include <QString>
#include <QStringList>
#include <QVariantMap>

#include "hal/obd/Elm327Link.h"
#include "hal/obd/ObdDtc.h"
#include "hal/obd/ObdMode01.h"

class Transport;

/**
 * @brief Timing and setup for one OBD service
 */
struct ObdServiceOptions {
  int pollIntervalMs = 1000;
  int staleAfterMs = 5000;        // No good reading for this long: obd/state becomes "stale"
  int reconnectMaxAttempts = 5;   // 0 means no reconnect: a lost link is a terminal error
  int reconnectBackoffMs = 500;   // Doubles on each attempt, capped at kMaxBackoffMs
  ObdInitOptions init;
};

/**
 * @brief Publishes OBD readings from an ELM327 adapter (ADR-0007, first spike)
 *
 * The service owns its transport and runs the poll loop on a worker thread, because one
 * exchange can block for up to the command timeout. It publishes two topics:
 *   - obd/state: "connecting", "connected", "reconnecting", "stale", "error" or "stopped",
 *     with a reason code
 *   - obd/pid:   one reading per successful PID read, with its timestamp
 *
 * All adapter writes go through Elm327Link, so only allowlisted commands reach the wire.
 */
class ObdService {
 public:
  using Publisher = std::function<void(const QString& topic, const QVariantMap& payload)>;

  /**
   * @param transport Transport to the adapter. The service takes ownership.
   * @param options Poll, stale and reconnect timing, and the adapter setup.
   * @param publish Receives every topic. Called from the worker thread.
   */
  ObdService(std::unique_ptr<Transport> transport, ObdServiceOptions options, Publisher publish);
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

  /**
   * @brief Queues a trouble-code read. The worker thread runs it and publishes obd/dtc/result.
   * @return false if the worker is not running, so no result will follow
   */
  bool requestDtcs(DtcKind kind);

 private:
  void run();
  void serveUntilStopped();
  bool bringUp();
  bool reconnect(const QString& reason);
  bool serveDtcRequests();
  bool waitFor(int delayMs, bool wakeForRequests);
  void publishState(const QString& state, const QString& reason);
  void publishReading(const ObdPidInfo& info, double value);

  std::unique_ptr<Transport> m_transport;
  std::unique_ptr<Elm327Link> m_link;
  std::unique_ptr<ObdPidReader> m_reader;
  ObdServiceOptions m_options;
  Publisher m_publish;

  std::thread m_thread;
  std::atomic<bool> m_running{false};
  std::mutex m_mutex;
  std::condition_variable m_wake;
  bool m_stopRequested = false;
  std::deque<DtcKind> m_dtcRequests;  // Guarded by m_mutex

  // Last state published, so obd/state is sent only when it changes. Written by the worker
  // thread, and by stop() after the worker has been joined.
  QString m_lastState;
  QString m_lastReason;
  qint64 m_lastGoodMs = 0;
};

/**
 * @brief The obd/dtc/result payload: the kind name, the codes, a count, a reason, and a timestamp
 *
 * An empty reason means the read succeeded. A failed read always has a reason. The kind name
 * is taken as text so that a request with an unknown kind can be answered in the same shape.
 */
QVariantMap obdDtcResultPayload(const QString& kindName, const QStringList& codes,
                                const QString& reason);

/**
 * @brief Builds and starts the OBD service from core.obd.* configuration
 *
 * Returns nullptr when core.obd.enabled is off, or when the configuration is refused. Each
 * refusal is logged with a reason code: the profile must be selectable, its family must match
 * core.obd.adapter, its transports must include core.obd.transport, and the transport must be
 * one this build implements (usb).
 */
std::unique_ptr<ObdService> startObdServiceFromConfig();
