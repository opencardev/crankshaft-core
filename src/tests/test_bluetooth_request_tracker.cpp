#include <gtest/gtest.h>

#include <QString>

#include "../services/websocket/BluetoothRequestTracker.h"

TEST(BluetoothRequestTrackerTest, FinishReturnsTheNameOnceThenNothing) {
  BluetoothRequestTracker tracker;
  tracker.start(QStringLiteral("AA:BB"), QStringLiteral("Speaker"));

  QString name;
  ASSERT_TRUE(tracker.finish(QStringLiteral("AA:BB"), name));
  EXPECT_EQ(name, QStringLiteral("Speaker"));
  EXPECT_FALSE(tracker.contains(QStringLiteral("AA:BB")));
  EXPECT_FALSE(tracker.finish(QStringLiteral("AA:BB"), name));
}

TEST(BluetoothRequestTrackerTest, FinishWithoutARequestReturnsFalse) {
  BluetoothRequestTracker tracker;
  QString name;
  EXPECT_FALSE(tracker.finish(QStringLiteral("AA:BB"), name));
}

TEST(BluetoothRequestTrackerTest, NameOfDoesNotEndTheRequest) {
  BluetoothRequestTracker tracker;
  tracker.start(QStringLiteral("AA:BB"), QStringLiteral("Speaker"));

  EXPECT_EQ(tracker.nameOf(QStringLiteral("AA:BB")), QStringLiteral("Speaker"));
  EXPECT_TRUE(tracker.contains(QStringLiteral("AA:BB")));
  EXPECT_TRUE(tracker.nameOf(QStringLiteral("11:22")).isEmpty());
}

TEST(BluetoothRequestTrackerTest, OlderTimeoutCannotEndANewerRequestForTheSameAddress) {
  BluetoothRequestTracker tracker;
  const quint64 first = tracker.start(QStringLiteral("AA:BB"), QStringLiteral("old"));
  const quint64 second = tracker.start(QStringLiteral("AA:BB"), QStringLiteral("new"));
  ASSERT_NE(first, second);

  QString name;
  EXPECT_FALSE(tracker.expire(QStringLiteral("AA:BB"), first, name));
  EXPECT_TRUE(tracker.contains(QStringLiteral("AA:BB")));

  ASSERT_TRUE(tracker.expire(QStringLiteral("AA:BB"), second, name));
  EXPECT_EQ(name, QStringLiteral("new"));
}

TEST(BluetoothRequestTrackerTest, ExpireAfterFinishDoesNothing) {
  BluetoothRequestTracker tracker;
  const quint64 id = tracker.start(QStringLiteral("AA:BB"), QStringLiteral("Speaker"));

  QString name;
  ASSERT_TRUE(tracker.finish(QStringLiteral("AA:BB"), name));
  EXPECT_FALSE(tracker.expire(QStringLiteral("AA:BB"), id, name));
}

TEST(BluetoothRequestTrackerTest, RequestsForDifferentAddressesAreIndependent) {
  BluetoothRequestTracker tracker;
  const quint64 a = tracker.start(QStringLiteral("AA:BB"), QStringLiteral("A"));
  tracker.start(QStringLiteral("11:22"), QStringLiteral("B"));

  QString name;
  ASSERT_TRUE(tracker.expire(QStringLiteral("AA:BB"), a, name));
  EXPECT_EQ(name, QStringLiteral("A"));
  EXPECT_TRUE(tracker.contains(QStringLiteral("11:22")));
}
