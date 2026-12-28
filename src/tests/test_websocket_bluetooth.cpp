#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QWebSocket>
#include <functional>

#include "../hal/wireless/BluetoothManager.h"
#include "../services/profile/ProfileManager.h"
#include "../services/service_manager/ServiceManager.h"
#include "../services/websocket/WebSocketServer.h"

namespace {

class FakeBluetoothManager : public BluetoothManager {
 public:
  using BluetoothManager::BluetoothManager;
  bool enabled = true;
  bool speakerConnected = false;

  bool initialise() override { return true; }
  void deinitialise() override {}
  bool isEnabled() const override { return enabled; }
  bool setEnabled(bool value) override { enabled = value; return true; }
  ConnectionState getConnectionState() const override { return ConnectionState::ON; }
  QString getLocalAddress() const override { return {}; }
  QString getLocalName() const override { return {}; }
  bool startDiscovery() override { return true; }
  bool stopDiscovery() override { return true; }
  bool isDiscovering() const override { return false; }
  QVector<BluetoothDevice> getDiscoveredDevices() const override {
    return {{QStringLiteral("Speaker"), QStringLiteral("AA:BB"), DeviceType::AUDIO, -50, true,
             speakerConnected, {}}};
  }
  QVector<BluetoothDevice> getPairedDevices() const override { return getDiscoveredDevices(); }
  bool pair(const QString&) override { return true; }
  bool unpair(const QString&) override { return true; }
  bool connect(const QString&) override { return true; }
  bool disconnect(const QString&) override { return true; }
  QVector<BluetoothDevice> getConnectedDevices() const override { return {}; }
  bool connectAudio(const QString&, AudioProfile) override { return true; }
  bool disconnectAudio(const QString&, AudioProfile) override { return true; }
  PairingResponse respondToPairing(const QString&, bool, const QString&) override { return {}; }
};

class WebSocketBluetoothTest : public ::testing::Test {
 protected:
  static constexpr quint16 kPort = 18099;

  // Before the fixture is made: its server needs the application object from the start.
  static void SetUpTestSuite() {
    if (!QCoreApplication::instance()) {
      static int argc = 1;
      static char name[] = "tests";
      static char* argv[] = {name, nullptr};
      new QCoreApplication(argc, argv);  // Lives until the process ends, like the real one.
    }
  }

  void SetUp() override {
    services.setBluetoothManagerFactoryForTesting([this](QObject* parent) {
      bluetooth = new FakeBluetoothManager(parent);
      return bluetooth;
    });
    server.setServiceManager(&services);
    QObject::connect(&client, &QWebSocket::textMessageReceived, &client, [this](const QString& text) {
      const QJsonObject event = QJsonDocument::fromJson(text.toUtf8()).object();
      events.append({event.value("topic").toString(), event.value("payload").toObject()});
    });
    client.open(QUrl(QStringLiteral("ws://127.0.0.1:%1").arg(kPort)));
    ASSERT_TRUE(waitFor([this] { return client.state() == QAbstractSocket::ConnectedState; }));
    send(QStringLiteral("subscribe"), QStringLiteral("bluetooth/#"));
  }

  void send(const QString& type, const QString& topic, const QJsonObject& payload = {}) {
    client.sendTextMessage(QString::fromUtf8(
        QJsonDocument(QJsonObject{{"type", type}, {"topic", topic}, {"payload", payload}})
            .toJson()));
  }

  bool waitFor(const std::function<bool()>& condition, int milliseconds = 3000) {
    QElapsedTimer timer;
    timer.start();
    while (!condition() && timer.elapsed() < milliseconds) {
      QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    return condition();
  }

  // The payload of the newest event on a topic, or an empty object.
  QJsonObject last(const QString& topic) const {
    for (auto it = events.crbegin(); it != events.crend(); ++it) {
      if (it->first == topic) return it->second;
    }
    return {};
  }

  QTemporaryDir config;
  ProfileManager profiles{config.path()};
  ServiceManager services{&profiles};
  FakeBluetoothManager* bluetooth = nullptr;
  WebSocketServer server{kPort};
  QWebSocket client;
  QList<QPair<QString, QJsonObject>> events;
};

}  // namespace

TEST_F(WebSocketBluetoothTest, SubscriberGetsTheCurrentState) {
  ASSERT_TRUE(waitFor([this] { return !last("bluetooth/state").isEmpty(); }));
  EXPECT_TRUE(last("bluetooth/state").value("enabled").toBool());
  const QJsonObject device = last("bluetooth/state").value("devices").toArray().first().toObject();
  EXPECT_EQ(device.value("name").toString(), QStringLiteral("Speaker"));
  EXPECT_FALSE(device.value("connected").toBool());
}

TEST_F(WebSocketBluetoothTest, DeviceChangesReachTheClient) {
  ASSERT_TRUE(waitFor([this] { return !last("bluetooth/state").isEmpty(); }));
  events.clear();
  bluetooth->speakerConnected = true;
  emit bluetooth->devicesDiscovered(bluetooth->getDiscoveredDevices());
  ASSERT_TRUE(waitFor([this] { return !last("bluetooth/state").isEmpty(); }));
  EXPECT_TRUE(last("bluetooth/state")
                  .value("devices").toArray().first().toObject().value("connected").toBool());
}

TEST_F(WebSocketBluetoothTest, ConnectResultWaitsForTheOutcome) {
  ASSERT_TRUE(waitFor([this] { return !last("bluetooth/state").isEmpty(); }));
  send(QStringLiteral("publish"), QStringLiteral("bluetooth/connect"), {{"address", "AA:BB"}});
  EXPECT_FALSE(waitFor([this] { return !last("bluetooth/connect/result").isEmpty(); }, 300));

  emit bluetooth->connectionFailed(QStringLiteral("AA:BB"), QStringLiteral("page timeout"));
  ASSERT_TRUE(waitFor([this] { return !last("bluetooth/connect/result").isEmpty(); }));
  EXPECT_FALSE(last("bluetooth/connect/result").value("success").toBool(true));
  EXPECT_EQ(last("bluetooth/connect/result").value("error").toString(),
            QStringLiteral("page timeout"));
}
