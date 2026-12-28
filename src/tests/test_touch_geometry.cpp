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

#include "services/android_auto/TouchGeometry.h"

TEST(TouchGeometryTest, SameSizeLeavesThePointUnchanged) {
  EXPECT_EQ(scaleTouchPoint({300, 200}, {1280, 720}, {1280, 720}), QPoint(300, 200));
}

TEST(TouchGeometryTest, PortraitPanelMapsToTheLandscapeStream) {
  const QSize panel(720, 1280);
  const QSize stream(1280, 720);
  EXPECT_EQ(scaleTouchPoint({0, 0}, panel, stream), QPoint(0, 0));
  EXPECT_EQ(scaleTouchPoint({360, 640}, panel, stream), QPoint(640, 360));
  EXPECT_EQ(scaleTouchPoint({720, 1280}, panel, stream), QPoint(1279, 719));
}

TEST(TouchGeometryTest, PointsOutsideAndEmptySizesStayInBounds) {
  EXPECT_EQ(scaleTouchPoint({-5, 900}, {1280, 720}, {1280, 720}), QPoint(0, 719));
  EXPECT_EQ(scaleTouchPoint({10, 10}, {0, 0}, {0, 0}), QPoint(0, 0));
}
