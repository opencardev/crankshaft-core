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

#include <QPoint>
#include <QSize>
#include <QtGlobal>

/// Converts a touch point from one coordinate space to another, scaling each axis separately, and
/// keeps the result inside the target.
inline auto scaleTouchPoint(const QPoint& point, const QSize& from, const QSize& to) -> QPoint {
  return {qBound(0, point.x() * to.width() / qMax(1, from.width()), qMax(0, to.width() - 1)),
          qBound(0, point.y() * to.height() / qMax(1, from.height()), qMax(0, to.height() - 1))};
}
