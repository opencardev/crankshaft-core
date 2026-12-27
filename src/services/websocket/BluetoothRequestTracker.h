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

#include <QHash>
#include <QString>

/**
 * @brief Pending Bluetooth requests, one per address, waiting for BlueZ to answer.
 *
 * Each request gets an id, and its timeout passes that id back. A timeout left over from an
 * earlier request for the same address therefore cannot end a newer one.
 */
class BluetoothRequestTracker {
 public:
  /// Starts a request for an address, replacing any earlier one. Returns the id for its timeout.
  auto start(const QString& address, const QString& name) -> quint64 {
    const quint64 id = m_nextId++;
    m_pending.insert(address, Pending{name, id});
    return id;
  }

  /// Ends the pending request for an address. Sets name and returns true if there was one.
  auto finish(const QString& address, QString& name) -> bool {
    const auto it = m_pending.find(address);
    if (it == m_pending.end()) {
      return false;
    }
    name = it->name;
    m_pending.erase(it);
    return true;
  }

  /// Ends the request only if it is still the one with this id. Sets name and returns true if so.
  auto expire(const QString& address, quint64 id, QString& name) -> bool {
    const auto it = m_pending.find(address);
    if (it == m_pending.end() || it->id != id) {
      return false;
    }
    name = it->name;
    m_pending.erase(it);
    return true;
  }

  /// The name of the device in a pending request, or empty. The request is not ended.
  [[nodiscard]] auto nameOf(const QString& address) const -> QString {
    return m_pending.value(address).name;
  }

  [[nodiscard]] auto contains(const QString& address) const -> bool {
    return m_pending.contains(address);
  }

 private:
  struct Pending {
    QString name;
    quint64 id;
  };

  QHash<QString, Pending> m_pending;
  quint64 m_nextId{1};
};
