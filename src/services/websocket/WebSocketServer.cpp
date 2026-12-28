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

#include "WebSocketServer.h"

#include <QBuffer>
#include <QDateTime>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSslCertificate>
#include <QSslKey>
#include <QStringList>
#include <QTimer>

#include "../android_auto/AndroidAutoService.h"
#include "../audio/AudioRouter.h"
#include "../config/ConfigService.h"
#include "../eventbus/EventBus.h"
#include "../logging/Logger.h"
#include "../obd/ObdService.h"
#include "../service_manager/ServiceManager.h"
#include "../../hal/wireless/BluetoothManager.h"
#include "../../hal/wireless/BluetoothPairingPrompts.h"

static auto normaliseVendorFilterList(const QVariant& rawValue) -> QStringList {
  QStringList values;

  if (!rawValue.isValid() || rawValue.isNull()) {
    return values;
  }

  if (rawValue.canConvert<QVariantList>()) {
    const QVariantList list = rawValue.toList();
    values.reserve(list.size());
    for (const QVariant& entry : list) {
      const QString token = entry.toString().trimmed();
      if (!token.isEmpty()) {
        values.append(token);
      }
    }
    return values;
  }

  QString tokenList = rawValue.toString().trimmed();
  if (tokenList.isEmpty()) {
    return values;
  }

  tokenList.replace(';', ',');
  const QStringList tokens = tokenList.split(',', Qt::SkipEmptyParts);
  for (const QString& token : tokens) {
    const QString trimmed = token.trimmed();
    if (!trimmed.isEmpty()) {
      values.append(trimmed);
    }
  }

  return values;
}

static auto videoTransportModeToString(AndroidAutoService::VideoTransportMode mode) -> QString {
  switch (mode) {
    case AndroidAutoService::VideoTransportMode::WEBSOCKET_JPEG:
      return QStringLiteral("websocket-jpeg");
    case AndroidAutoService::VideoTransportMode::WEBSOCKET_H264:
      return QStringLiteral("websocket-h264");
    case AndroidAutoService::VideoTransportMode::WEBRTC:
      return QStringLiteral("webrtc");
  }

  return QStringLiteral("unknown");
}

static auto extractH264ParameterSets(const QByteArray& frameData) -> QByteArray {
  struct NaluStart {
    int start{0};
    int payload{0};
  };

  QList<NaluStart> nalus;
  for (int index = 0; index + 3 < frameData.size(); ++index) {
    if (frameData.at(index) != '\0' || frameData.at(index + 1) != '\0') {
      continue;
    }

    if (frameData.at(index + 2) == '\x01') {
      nalus.append({index, index + 3});
    } else if (index + 4 < frameData.size() && frameData.at(index + 2) == '\0' &&
               frameData.at(index + 3) == '\x01') {
      nalus.append({index, index + 4});
      ++index;
    }
  }

  QByteArray parameterSets;
  for (int index = 0; index < nalus.size(); ++index) {
    const NaluStart& nalu = nalus.at(index);
    if (nalu.payload >= frameData.size()) {
      continue;
    }

    const int type = static_cast<unsigned char>(frameData.at(nalu.payload)) & 0x1F;
    if (type != 7 && type != 8) {
      continue;
    }

    const int end = index + 1 < nalus.size() ? nalus.at(index + 1).start : frameData.size();
    parameterSets.append(frameData.constData() + nalu.start, end - nalu.start);
  }

  return parameterSets;
}

WebSocketServer::WebSocketServer(quint16 port, QObject* parent)
    : QObject(parent),
      m_server(new QWebSocketServer("CrankshaftCore", QWebSocketServer::NonSecureMode, this)),
      m_serviceManager(nullptr),
      m_secureModeEnabled(false) {
  Logger::instance().info(QString("Initializing WebSocket server on port %1...").arg(port));

  // OBD readings are published on the EventBus. Relay the obd/ topics to clients, so a client
  // sees them as it sees other events.
  connect(&EventBus::instance(), &EventBus::messagePublished, this,
          [this](const QString& topic, const QVariantMap& payload) {
            if (topic.startsWith(QStringLiteral("obd/"))) {
              broadcastEvent(topic, payload);
            }
          });

  m_renegotiationCooldownMs = qBound(
    1000,
    ConfigService::instance()
      .get("core.android_auto.websocket.renegotiation_cooldown_ms", 8000)
      .toInt(),
    60000);
    m_connectedRenegotiationGraceMs = qBound(
      2000,
      ConfigService::instance()
        .get("core.android_auto.websocket.renegotiation_connected_grace_ms", 20000)
        .toInt(),
      180000);
      m_requireClientHello =
        ConfigService::instance().get("core.websocket.client_contract.require_hello", false).toBool();
      m_requiredClientProtocolVersion = qBound(
        1,
        ConfigService::instance()
          .get("core.websocket.client_contract.required_protocol_version", 1)
          .toInt(),
        100);
      m_minClientVersionMajor = qBound(
        0,
        ConfigService::instance().get("core.websocket.client_contract.min_client_major", 0).toInt(),
        1000);
      m_requireAndroidAutoCapability = ConfigService::instance()
                         .get("core.websocket.client_contract.require_aa_capability",
                          false)
                         .toBool();

  if (m_server->listen(QHostAddress::Any, port)) {
    Logger::instance().info(QString("WebSocket server listening on port %1 (ws://)").arg(port));
    connect(m_server, &QWebSocketServer::newConnection, this, &WebSocketServer::onNewConnection);
  } else {
    Logger::instance().error(QString("Failed to start WebSocket server on port %1: %2")
                                 .arg(port)
                                 .arg(m_server->errorString()));
  }

  m_scanTimeoutTimer.setSingleShot(true);
  connect(&m_scanTimeoutTimer, &QTimer::timeout, this, &WebSocketServer::onScanTimeout);
}

WebSocketServer::~WebSocketServer() {
  m_server->close();
  qDeleteAll(m_clients);
}

bool WebSocketServer::isListening() const {
  return m_server->isListening();
}

void WebSocketServer::setServiceManager(ServiceManager* serviceManager) {
  m_serviceManager = serviceManager;
  Logger::instance().info("[WebSocketServer] ServiceManager registered");
}

void WebSocketServer::initializeServiceConnections() {
  if (!m_serviceManager) {
    Logger::instance().debug("[WebSocketServer] ServiceManager not available");
    return;
  }

  Logger::instance().info("[WebSocketServer] Initializing service connections...");
  setupAndroidAutoConnections();

  // A speaker can start pairing by itself, before any client sends a bluetooth/ topic. So
  // connect the pairing signals as soon as the Bluetooth service runs, and again each time
  // it starts.
  if (BluetoothManager* manager = m_serviceManager->getBluetoothManager()) {
    connectBluetoothPairingSignals(manager);
  }
  connect(m_serviceManager, &ServiceManager::serviceStarted, this,
          [this](const QString& deviceName, bool success) {
            if (!success || deviceName != QLatin1String("Bluetooth")) {
              return;
            }
            if (BluetoothManager* manager = m_serviceManager->getBluetoothManager()) {
              connectBluetoothPairingSignals(manager);
            }
          });
}

void WebSocketServer::onNewConnection() {
  QWebSocket* client = m_server->nextPendingConnection();

  Logger::instance().info(
      QString("[WebSocketServer] New WebSocket connection from %1, Total clients: %2")
          .arg(client->peerAddress().toString())
          .arg(m_clients.size() + 1));

  connect(client, &QWebSocket::textMessageReceived, this, &WebSocketServer::onTextMessageReceived);
  connect(client, &QWebSocket::disconnected, this, &WebSocketServer::onClientDisconnected);

  m_clients.append(client);
  m_subscriptions[client] = QStringList();
  m_clientHelloReceived[client] = false;
  m_clientVersion[client] = QString();
  m_clientKind[client] = QStringLiteral("unknown");
  m_clientProtocolVersion[client] = 0;
  m_clientCapabilities[client] = QSet<QString>();
}

void WebSocketServer::onTextMessageReceived(const QString& message) {
  QWebSocket* client = qobject_cast<QWebSocket*>(sender());
  if (!client) return;

  QJsonParseError parseError;
  QJsonDocument doc = QJsonDocument::fromJson(message.toUtf8(), &parseError);
  if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
    Logger::instance().warning(
        QString("[WebSocketServer] Invalid JSON message: %1").arg(parseError.errorString()));
    sendError(client, QStringLiteral("invalid_json"));
    return;
  }

  QJsonObject obj = doc.object();
  QString error;
  if (!validateMessage(obj, error)) {
    Logger::instance().warning(QString("[WebSocketServer] Invalid message: %1").arg(error));
    sendError(client, error);
    return;
  }

  QString type = obj.value("type").toString();

  if (type == "subscribe") {
    if (!isClientContractSatisfied(client)) {
      sendError(client, QStringLiteral("client_contract_not_satisfied"));
      return;
    }
    QString topic = obj.value("topic").toString();
    handleSubscribe(client, topic);
  } else if (type == "unsubscribe") {
    if (!isClientContractSatisfied(client)) {
      sendError(client, QStringLiteral("client_contract_not_satisfied"));
      return;
    }
    QString topic = obj.value("topic").toString();
    handleUnsubscribe(client, topic);
  } else if (type == "publish") {
    QString topic = obj.value("topic").toString();
    QVariantMap payload = obj.value("payload").toObject().toVariantMap();

    if (topic == QStringLiteral("client/hello")) {
      handleClientHello(client, payload);
      return;
    }

    if (!isClientContractSatisfied(client)) {
      sendError(client, QStringLiteral("client_contract_not_satisfied"));
      return;
    }

    handlePublish(topic, payload);
  } else if (type == "service_command") {
    if (!isClientContractSatisfied(client)) {
      sendError(client, QStringLiteral("client_contract_not_satisfied"));
      return;
    }
    QString command = obj.value("command").toString();
    QString commandError;
    if (!validateServiceCommand(command, commandError)) {
      Logger::instance().warning(
          QString("[WebSocketServer] Rejected service command: %1").arg(commandError));
      sendError(client, commandError);
      return;
    }
    QVariantMap params = obj.value("params").toObject().toVariantMap();
    handleServiceCommand(client, command, params);
  } else if (type == "admin_api") {
    handleAdminApiRequest(client, obj);
  } else if (type == "client_hello") {
    handleClientHello(client, obj.value(QStringLiteral("payload")).toObject().toVariantMap());
  }
}

void WebSocketServer::onClientDisconnected() {
  QWebSocket* client = qobject_cast<QWebSocket*>(sender());
  if (client) {
    Logger::instance().info(
        QString("Client disconnected: %1").arg(client->peerAddress().toString()));
    m_clients.removeOne(client);
    m_subscriptions.remove(client);
    m_clientHelloReceived.remove(client);
    m_clientVersion.remove(client);
    m_clientKind.remove(client);
    m_clientProtocolVersion.remove(client);
    m_clientCapabilities.remove(client);
    client->deleteLater();
  }
}

bool WebSocketServer::isClientContractSatisfied(QWebSocket* client) const {
  if (!client) {
    return false;
  }

  return isClientContractSatisfied(m_requireClientHello, m_clientHelloReceived.value(client, false));
}

bool WebSocketServer::isClientContractSatisfied(bool requireClientHello,
                                                bool clientHelloReceived) {
  if (!requireClientHello) {
    return true;
  }

  return clientHelloReceived;
}

int WebSocketServer::parseVersionMajor(const QString& version) {
  static const QRegularExpression majorPattern(QStringLiteral("^(\\d+)"));
  const QRegularExpressionMatch match = majorPattern.match(version.trimmed());
  if (!match.hasMatch()) {
    return -1;
  }

  bool ok = false;
  const int major = match.captured(1).toInt(&ok);
  return ok ? major : -1;
}

WebSocketServer::ClientHelloDecision WebSocketServer::evaluateClientHello(
    const ClientHelloPayload& payload,
    const ClientHelloContractConfig& config) {
  if (payload.clientKind.trimmed().isEmpty()) {
    return ClientHelloDecision::MissingClientKind;
  }

  if (payload.protocolVersion < config.requiredClientProtocolVersion) {
    return ClientHelloDecision::ProtocolMismatch;
  }

  if (config.minClientVersionMajor > 0) {
    const int majorVersion = parseVersionMajor(payload.clientVersion);
    if (majorVersion >= 0 && majorVersion < config.minClientVersionMajor) {
      return ClientHelloDecision::VersionTooOld;
    }
  }

  if (config.requireAndroidAutoCapability &&
      !payload.capabilities.contains(QStringLiteral("android_auto"))) {
    return ClientHelloDecision::MissingRequiredCapability;
  }

  return ClientHelloDecision::Accepted;
}

QString WebSocketServer::clientHelloDecisionError(ClientHelloDecision decision) {
  switch (decision) {
    case ClientHelloDecision::Accepted:
      return QString();
    case ClientHelloDecision::MissingClientKind:
      return QStringLiteral("client_hello_missing_client_kind");
    case ClientHelloDecision::ProtocolMismatch:
      return QStringLiteral("client_hello_protocol_mismatch");
    case ClientHelloDecision::VersionTooOld:
      return QStringLiteral("client_hello_version_too_old");
    case ClientHelloDecision::MissingRequiredCapability:
      return QStringLiteral("client_hello_missing_required_capability");
  }

  return QStringLiteral("client_hello_rejected");
}

void WebSocketServer::handleClientHello(QWebSocket* client, const QVariantMap& payload) {
  if (!client) {
    return;
  }

  const QString clientKind = payload.value(QStringLiteral("client_kind")).toString().trimmed();
  const QString clientVersion = payload.value(QStringLiteral("client_version")).toString().trimmed();
  const int protocolVersion = payload.value(QStringLiteral("client_protocol_version")).toInt();
  const QVariantList capabilitiesRaw = payload.value(QStringLiteral("capabilities")).toList();

  QSet<QString> capabilities;
  for (const QVariant& entry : capabilitiesRaw) {
    const QString cap = entry.toString().trimmed();
    if (!cap.isEmpty()) {
      capabilities.insert(cap);
    }
  }

  const ClientHelloPayload helloPayload{clientKind, clientVersion, protocolVersion, capabilities};
  const ClientHelloContractConfig contractConfig{m_requireClientHello,
                                                 m_requiredClientProtocolVersion,
                                                 m_minClientVersionMajor,
                                                 m_requireAndroidAutoCapability};
  const ClientHelloDecision decision = evaluateClientHello(helloPayload, contractConfig);

  if (decision != ClientHelloDecision::Accepted) {
    const QString errorCode = clientHelloDecisionError(decision);
    Logger::instance().warning(
        QString("[WebSocketServer] Rejecting client hello: kind=%1 version=%2 protocol=%3 error=%4")
            .arg(clientKind)
            .arg(clientVersion)
            .arg(protocolVersion)
            .arg(errorCode));
    sendError(client, errorCode);
    if (m_requireClientHello) {
      client->close();
    }
    return;
  }

  m_clientHelloReceived[client] = true;
  m_clientKind[client] = clientKind;
  m_clientVersion[client] = clientVersion;
  m_clientProtocolVersion[client] = protocolVersion;
  m_clientCapabilities[client] = capabilities;

  Logger::instance().info(
      QString("[WebSocketServer] Client hello accepted: kind=%1 version=%2 protocol=%3 "
              "capabilities=[%4]")
          .arg(clientKind)
          .arg(clientVersion)
          .arg(protocolVersion)
          .arg(QStringList(capabilities.values()).join(',')));
}

void WebSocketServer::handleSubscribe(QWebSocket* client, const QString& topic) {
  if (!m_subscriptions[client].contains(topic)) {
    m_subscriptions[client].append(topic);
    Logger::instance().info(QString("[WebSocketServer] Client subscribed to topic: %1").arg(topic));
    Logger::instance().info(QString("[WebSocketServer] Client now has %1 subscriptions")
                                .arg(m_subscriptions[client].size()));
    for (const auto& sub : std::as_const(m_subscriptions[client])) {
      Logger::instance().debug(QString("[WebSocketServer]   - %1").arg(sub));
    }

    // Send the current audio state so a new client shows the real volume, mute and balance
    if (topic == QStringLiteral("audio/state")) {
      sendAudioStateTo(client);
    }

    // Send the current Bluetooth state, so a new client does not show Bluetooth as disabled
    if (topic.startsWith(QStringLiteral("bluetooth/")) && m_serviceManager &&
        startedBluetoothManager()) {
      broadcastBluetoothState();
    }

    // Send current Android Auto state when subscribing to android-auto topics
    if (topic.startsWith("android-auto") && m_serviceManager) {
      AndroidAutoService* aaService = m_serviceManager->getAndroidAutoService();
      if (aaService) {
        Logger::instance().info(
            "[WebSocketServer] Sending current Android Auto state to new subscriber");
        int currentState = static_cast<int>(aaService->getConnectionState());
        onAndroidAutoStateChanged(currentState);

        // If connected, also send device info
        if (aaService->isConnected()) {
          AndroidAutoService::AndroidDevice device = aaService->getConnectedDevice();
          QVariantMap deviceMap;
          deviceMap["serial_number"] = device.serialNumber;
          deviceMap["manufacturer"] = device.manufacturer;
          deviceMap["model"] = device.model;
          deviceMap["android_version"] = device.androidVersion;
          deviceMap["connected"] = device.connected;
          onAndroidAutoConnected(deviceMap);
        }

        if (m_hasProjectionStatus) {
          onAndroidAutoProjectionStatus(m_lastProjectionStatus);
        }
      }
    }
  } else {
    Logger::instance().debug(
        QString("[WebSocketServer] Client already subscribed to: %1").arg(topic));
  }
}

namespace {

// The devices BlueZ has found, in the shape the UI reads.
QVariantList bluetoothDeviceList(BluetoothManager& manager) {
  const QVector<BluetoothManager::BluetoothDevice> discovered = manager.getDiscoveredDevices();
  QVariantList devices;
  devices.reserve(discovered.size());
  for (const auto& dev : discovered) {
    devices.append(QVariantMap{{QStringLiteral("address"), dev.address},
                               {QStringLiteral("name"), dev.name},
                               {QStringLiteral("paired"), dev.paired},
                               {QStringLiteral("connected"), dev.connected},
                               {QStringLiteral("rssi"), dev.rssi}});
  }
  return devices;
}

}  // namespace

void WebSocketServer::setObdService(ObdService* obdService) {
  m_obdService = obdService;
}

// Starts a trouble-code read. The result arrives later as obd/dtc/result from the service. A
// request that cannot run is answered at once, in the same result shape.
void WebSocketServer::handleDtcRequest(const QVariantMap& payload) {
  const QString kindName = payload.value(QStringLiteral("kind")).toString();
  DtcKind kind = DtcKind::Stored;
  if (!parseDtcKind(kindName, &kind)) {
    broadcastEvent(QStringLiteral("obd/dtc/result"),
                   obdDtcResultPayload(kindName, {}, QStringLiteral("invalid_kind")));
  } else if (!m_obdService) {
    broadcastEvent(QStringLiteral("obd/dtc/result"),
                   obdDtcResultPayload(kindName, {}, QStringLiteral("obd_disabled")));
  } else if (!m_obdService->requestDtcs(kind)) {
    broadcastEvent(QStringLiteral("obd/dtc/result"),
                   obdDtcResultPayload(kindName, {}, QStringLiteral("obd_not_running")));
  }
}

void WebSocketServer::handlePublish(const QString& topic, const QVariantMap& payload) {
  if (topic == QStringLiteral("obd/dtc/request")) {
    handleDtcRequest(payload);
    return;
  }

  if (topic.startsWith(QStringLiteral("android-auto/")) && m_serviceManager) {
    AndroidAutoService* aaService = m_serviceManager->getAndroidAutoService();
    if (aaService) {
      if (topic.startsWith(QStringLiteral("android-auto/webrtc/"))) {
        Logger::instance().info(
            QString("[WebSocketServer] Forwarding Android Auto WebRTC signaling topic to service: %1")
                .arg(topic));
        aaService->handleWebRtcSignalingMessage(topic, payload);
        return;
      }

      if (topic == QStringLiteral("android-auto/launch")) {
        const QString serialNumber = payload.value(QStringLiteral("serial_number")).toString();
        if (serialNumber.isEmpty()) {
          aaService->startSearching();
        } else {
          aaService->connectToDevice(serialNumber);
        }
      } else if (topic == QStringLiteral("android-auto/renegotiate") ||
                 topic == QStringLiteral("android-auto/reconnect")) {
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        const auto state = aaService->getConnectionState();

        const bool projectionReady =
          m_lastProjectionStatus.value(QStringLiteral("projection_ready")).toBool(false);
        const bool controlVersionReceived =
          m_lastProjectionStatus.value(QStringLiteral("control_version_received")).toBool(false);
        const bool serviceDiscoveryCompleted =
          m_lastProjectionStatus.value(QStringLiteral("service_discovery_completed")).toBool(false);

        if (state == AndroidAutoService::ConnectionState::CONNECTED) {
          const qint64 connectedAgeMs =
            m_lastConnectedStateMs > 0 ? (nowMs - m_lastConnectedStateMs) : LLONG_MAX;
          const bool hasBringupProgress =
            projectionReady || controlVersionReceived || serviceDiscoveryCompleted;

          if (connectedAgeMs >= 0 && connectedAgeMs < m_connectedRenegotiationGraceMs &&
            hasBringupProgress) {
          Logger::instance().warning(
            QString("[WebSocketServer] Suppressed Android Auto renegotiation "
                "(connected warm-up grace active, age=%1 ms, grace=%2 ms, "
                "projection_ready=%3, control_version_received=%4, "
                "service_discovery_completed=%5, topic=%6)")
              .arg(connectedAgeMs)
              .arg(m_connectedRenegotiationGraceMs)
              .arg(projectionReady ? QStringLiteral("true") : QStringLiteral("false"))
              .arg(controlVersionReceived ? QStringLiteral("true") : QStringLiteral("false"))
              .arg(serviceDiscoveryCompleted ? QStringLiteral("true") : QStringLiteral("false"))
              .arg(topic));
          return;
          }
        }

        const qint64 elapsedSinceLastMs =
          m_lastRenegotiationRequestMs > 0 ? (nowMs - m_lastRenegotiationRequestMs) : LLONG_MAX;
        if (m_lastRenegotiationRequestMs > 0 &&
          elapsedSinceLastMs >= 0 && elapsedSinceLastMs < m_renegotiationCooldownMs) {
          const qint64 remainingMs = m_renegotiationCooldownMs - elapsedSinceLastMs;
          Logger::instance().warning(
            QString("[WebSocketServer] Suppressed Android Auto renegotiation (cooldown active, "
                "remaining %1 ms, elapsed %2 ms, topic=%3)")
              .arg(remainingMs)
              .arg(elapsedSinceLastMs)
              .arg(topic));
          return;
        }

        m_lastRenegotiationRequestMs = nowMs;

        const int relaunchDelayMs =
            qBound(1500, payload.value(QStringLiteral("relaunch_delay_ms"), 2500).toInt(), 30000);

        Logger::instance().info(
          QString("[WebSocketServer] Accepting Android Auto renegotiation "
              "(topic=%1, relaunch delay %2 ms, cooldown %3 ms)")
            .arg(topic)
            .arg(relaunchDelayMs)
            .arg(m_renegotiationCooldownMs));

        aaService->disconnect();

        QTimer::singleShot(relaunchDelayMs, this, [this]() {
          if (!m_serviceManager) {
            return;
          }

          AndroidAutoService* renegotiateService = m_serviceManager->getAndroidAutoService();
          if (!renegotiateService) {
            return;
          }

          if (!renegotiateService->startSearching()) {
            Logger::instance().warning(
                "[WebSocketServer] Android Auto renegotiation startSearching() returned false");
          }
        });
      } else if (topic == QStringLiteral("android-auto/disconnect") ||
                 topic == QStringLiteral("android-auto/terminate")) {
        aaService->disconnect();
      } else if (topic == QStringLiteral("android-auto/display/resolution")) {
        // Dynamic display resolution update from client to configure scaling on the server.
        const int width = payload.value(QStringLiteral("width")).toInt();
        const int height = payload.value(QStringLiteral("height")).toInt();
        if (width > 0 && height > 0) {
          Logger::instance().info(
              QString("[WebSocketServer] Received display resolution update from UI: %1x%2").arg(width).arg(height));
          aaService->setDisplayResolution(QSize(width, height));
        }
      } else if (topic == QStringLiteral("android-auto/display/fps")) {
        const int fps = payload.value(QStringLiteral("fps")).toInt();
        if (fps > 0) {
          Logger::instance().info(
              QString("[WebSocketServer] Received display framerate update from UI: %1 fps")
                  .arg(fps));
          aaService->setFramerate(fps);
        }
      } else if (topic == QStringLiteral("android-auto/touch")) {
        ++m_touchEventCount;
        const QSize displayResolution = aaService->getDisplayResolution();
        Logger::instance().info(
            QString("[WebSocketServer] AA touch received #%1: payload=%2 display=%3x%4")
                .arg(m_touchEventCount)
                .arg(QString::fromUtf8(QJsonDocument(QJsonObject::fromVariantMap(payload)).toJson(QJsonDocument::Compact)))
                .arg(displayResolution.width())
                .arg(displayResolution.height()));
        const double rawX = payload.value(QStringLiteral("x")).toDouble();
        const double rawY = payload.value(QStringLiteral("y")).toDouble();

        int x = static_cast<int>(rawX);
        int y = static_cast<int>(rawY);

        if (rawX >= 0.0 && rawX <= 1.0) {
          x = static_cast<int>(rawX * static_cast<double>(displayResolution.width()));
        }
        if (rawY >= 0.0 && rawY <= 1.0) {
          y = static_cast<int>(rawY * static_cast<double>(displayResolution.height()));
        }

        x = qBound(0, x, qMax(0, displayResolution.width() - 1));
        y = qBound(0, y, qMax(0, displayResolution.height() - 1));

        const QString actionName = payload.value(QStringLiteral("action")).toString();
        int action = 2;
        if (actionName == QStringLiteral("down") || actionName == QStringLiteral("press")) {
          action = 0;
        } else if (actionName == QStringLiteral("up") || actionName == QStringLiteral("release")) {
          action = 1;
        }

        const bool accepted = aaService->sendTouchInput(x, y, action);
        Logger::instance().info(
            QString("[WebSocketServer] AA touch dispatch #%1: raw=%2,%3 mapped=%4,%5 "
                    "actionName=%6 action=%7 accepted=%8")
                .arg(m_touchEventCount)
                .arg(rawX, 0, 'f', 3)
                .arg(rawY, 0, 'f', 3)
                .arg(x)
                .arg(y)
                .arg(actionName)
                .arg(action)
                .arg(accepted ? QStringLiteral("true") : QStringLiteral("false")));
      } else if (topic == QStringLiteral("android-auto/key")) {
        const QString keyName = payload.value(QStringLiteral("key")).toString().toUpper();
        const QString keyAction = payload.value(QStringLiteral("action")).toString().toLower();
        int keyCode = payload.value(QStringLiteral("key_code"), -1).toInt();

        if (keyCode < 0) {
          if (keyName == QStringLiteral("BACK")) {
            keyCode = 4;
          } else if (keyName == QStringLiteral("HOME")) {
            keyCode = 3;
          }
        }

        if (keyCode >= 0) {
          if (keyAction == QStringLiteral("down")) {
            aaService->sendKeyInput(keyCode, 0);
          } else if (keyAction == QStringLiteral("up")) {
            aaService->sendKeyInput(keyCode, 1);
          } else {
            aaService->sendKeyInput(keyCode, 0);
            aaService->sendKeyInput(keyCode, 1);
          }
        }
      }
    }
  }

  if (topic.startsWith(QStringLiteral("audio/")) && m_serviceManager) {
    handleAudioPublish(topic, payload);
    return;
  }

  if (topic.startsWith(QStringLiteral("bluetooth/")) && m_serviceManager) {
    BluetoothManager* bluetoothManager = startedBluetoothManager();
    if (!bluetoothManager) {
      broadcastEvent(QStringLiteral("bluetooth/error"),
                     QVariantMap{{QStringLiteral("error"),
                                  QStringLiteral("Bluetooth service unavailable")}});
    } else if (topic == QStringLiteral("bluetooth/enabled")) {
      const bool enabled = payload.value(QStringLiteral("enabled"), false).toBool();
      const bool requestAccepted = bluetoothManager->setEnabled(enabled);
      const bool currentEnabled = bluetoothManager->isEnabled();
      const bool success = requestAccepted || (currentEnabled == enabled);
      broadcastEvent(QStringLiteral("bluetooth/enabled/result"),
                     QVariantMap{{QStringLiteral("success"), success},
                                 {QStringLiteral("enabled"), currentEnabled},
                                 {QStringLiteral("requested_enabled"), enabled},
                                 {QStringLiteral("error"),
                                  success ? QString() : QStringLiteral("Failed to update Bluetooth enabled state")}});
    } else if (topic == QStringLiteral("bluetooth/scan/request")) {
      const bool success = bluetoothManager->startDiscovery();
      // The scan is running once the request is accepted. Its devices arrive as they are found.
      broadcastEvent(QStringLiteral("bluetooth/scan/result"),
                     QVariantMap{{QStringLiteral("success"), success},
                                 {QStringLiteral("discovering"), success},
                                 {QStringLiteral("devices"), bluetoothDeviceList(*bluetoothManager)},
                                 {QStringLiteral("error"),
                                  success ? QString() : QStringLiteral("Failed to start Bluetooth discovery")}});
      if (success) {
        const int timeoutSecs =
            ConfigService::instance().get("core.bluetooth.discovery_timeout_seconds", 60).toInt();
        m_cachedBluetoothManager = bluetoothManager;
        m_scanTimeoutTimer.start(timeoutSecs * 1000);
        Logger::instance().info(
            QString("[WebSocketServer] Bluetooth scan started; timeout in %1s").arg(timeoutSecs));
      }
    } else if (topic == QStringLiteral("bluetooth/devices/request")) {
      // Lists what has been found so far. Unlike scan/request, this does not start a scan.
      broadcastEvent(QStringLiteral("bluetooth/scan/result"),
                     QVariantMap{{QStringLiteral("success"), true},
                                 {QStringLiteral("discovering"), bluetoothManager->isDiscovering()},
                                 {QStringLiteral("devices"), bluetoothDeviceList(*bluetoothManager)},
                                 {QStringLiteral("error"), QString()}});
    } else if (topic == QStringLiteral("bluetooth/scan/stop")) {
      m_scanTimeoutTimer.stop();
      m_cachedBluetoothManager = nullptr;
      const bool success = bluetoothManager->stopDiscovery();
      // Once stopped, the scan is no longer running. If the stop failed, it may still be.
      broadcastEvent(QStringLiteral("bluetooth/scan/stopped"),
                     QVariantMap{{QStringLiteral("success"), success},
                                 {QStringLiteral("discovering"),
                                  success ? false : bluetoothManager->isDiscovering()},
                                 {QStringLiteral("error"),
                                  success ? QString() : QStringLiteral("Failed to stop Bluetooth discovery")}});
    } else if (topic == QStringLiteral("bluetooth/pair")) {
      const QString address = payload.value(QStringLiteral("address"),
                                            payload.value(QStringLiteral("id")))
                                  .toString();
      const QString name = payload.value(QStringLiteral("name"), address).toString();
      if (address.isEmpty() || !bluetoothManager->pair(address)) {
        broadcastPairResult(address, name, false, QStringLiteral("Failed to pair Bluetooth device"));
      } else {
        // The outcome comes later, from devicePaired or pairingFailed. If neither arrives,
        // the pair is reported as failed rather than left pending for the client.
        constexpr int kPairResultTimeoutMs = 90 * 1000;
        const quint64 requestId = m_pairRequests.start(address, name);
        QTimer::singleShot(kPairResultTimeoutMs, this, [this, address, requestId]() {
          QString pendingName;
          if (m_pairRequests.expire(address, requestId, pendingName)) {
            broadcastPairResult(address, pendingName, false, QStringLiteral("Pairing timed out"));
          }
        });
      }
    } else if (topic == QStringLiteral("bluetooth/pairing/respond")) {
      handlePairingResponse(bluetoothManager, payload);
    } else if (topic == QStringLiteral("bluetooth/connect")) {
      const QString address = payload.value(QStringLiteral("address"),
                                            payload.value(QStringLiteral("id")))
                                  .toString();
      const QString name = payload.value(QStringLiteral("name"), address).toString();
      if (address.isEmpty() || !bluetoothManager->connect(address)) {
        broadcastConnectResult(address, name, false,
                               QStringLiteral("Failed to connect Bluetooth device"));
      } else {
        // The result comes from BlueZ later: connected or connectionFailed. The timer is a
        // fallback, in case BlueZ never answers.
        constexpr int kConnectResultTimeoutMs = 60 * 1000;
        const quint64 requestId = m_connectRequests.start(address, name);
        QTimer::singleShot(kConnectResultTimeoutMs, this, [this, address, requestId]() {
          QString pendingName;
          if (m_connectRequests.expire(address, requestId, pendingName)) {
            broadcastConnectResult(address, pendingName, false,
                                   QStringLiteral("Connection timed out"));
          }
        });
      }
    } else if (topic == QStringLiteral("bluetooth/disconnect")) {
      const QString address = payload.value(QStringLiteral("address"),
                                            payload.value(QStringLiteral("id")))
                                  .toString();
      if (address.isEmpty() || !bluetoothManager->disconnect(address)) {
        broadcastDisconnectResult(address, false,
                                  QStringLiteral("Failed to disconnect Bluetooth device"));
      }
      // Otherwise the result comes from BlueZ: deviceDisconnected or disconnectionFailed.
    } else if (topic == QStringLiteral("bluetooth/unpair")) {
      const QString address = payload.value(QStringLiteral("address"),
                                            payload.value(QStringLiteral("id")))
                                  .toString();
      const QString name = payload.value(QStringLiteral("name"), address).toString();
      const bool success = !address.isEmpty() && bluetoothManager->unpair(address);
      broadcastEvent(QStringLiteral("bluetooth/unpair/result"),
                     QVariantMap{{QStringLiteral("success"), success},
                                 {QStringLiteral("id"), address},
                                 {QStringLiteral("address"), address},
                                 {QStringLiteral("name"), name},
                                 {QStringLiteral("error"),
                                  success ? QString() : QStringLiteral("Failed to unpair Bluetooth device")}});
    }
  }

  EventBus::instance().publish(topic, payload);
}

namespace {

QVariantMap audioStateOrUnavailable(const AudioRouter* router) {
  if (!router) {
    QVariantMap unavailable;
    unavailable[QStringLiteral("available")] = false;
    return unavailable;
  }
  return router->stateSnapshot();
}

// Apply a parsed audio command. On rejection, reason is the code to send to clients.
bool applyAudioCommand(AudioRouter& router, const WebSocketServer::AudioCommand& command,
                       QString& reason) {
  const QString& topic = command.topic;
  if (topic == QStringLiteral("audio/volume/set")) {
    reason = QStringLiteral("out_of_range");
    return router.setVolume(command.intValue);
  }
  if (topic == QStringLiteral("audio/mute/set")) {
    reason = QStringLiteral("invalid_payload");
    return router.setMuted(command.boolValue);
  }
  if (topic == QStringLiteral("audio/balance/set")) {
    reason = QStringLiteral("out_of_range");
    return router.setBalance(command.intValue);
  }
  if (topic == QStringLiteral("audio/ducking/set")) {
    reason = QStringLiteral("invalid_payload");
    return router.enableAudioDucking(command.boolValue);
  }
  if (topic == QStringLiteral("audio/bluetooth_auto_select/set")) {
    reason = QStringLiteral("invalid_payload");
    return router.setBluetoothAutoSelect(command.boolValue);
  }

  // audio/output/set. An empty device selects the system default; any other id must be listed.
  if (!command.device.isEmpty() && !router.hasOutput(command.device)) {
    reason = QStringLiteral("output_not_found");
    return false;
  }
  reason = QStringLiteral("output_unavailable");
  return router.setOutputDevice(command.device);
}

}  // namespace

bool WebSocketServer::parseAudioCommand(const QString& topic, const QVariantMap& payload,
                                        AudioCommand& command, QString& reason) {
  command = AudioCommand{};
  command.topic = topic;
  reason = QStringLiteral("invalid_payload");

  // Each value is checked against its type here. The router then checks its range.
  if (topic == QStringLiteral("audio/volume/set") || topic == QStringLiteral("audio/balance/set")) {
    const QString key = topic == QStringLiteral("audio/volume/set") ? QStringLiteral("volume")
                                                                     : QStringLiteral("balance");
    bool ok = false;
    command.intValue = payload.value(key).toInt(&ok);
    return ok;
  }
  if (topic == QStringLiteral("audio/mute/set") || topic == QStringLiteral("audio/ducking/set") ||
      topic == QStringLiteral("audio/bluetooth_auto_select/set")) {
    const QString key = topic == QStringLiteral("audio/mute/set") ? QStringLiteral("muted")
                                                                   : QStringLiteral("enabled");
    const QVariant value = payload.value(key);
    if (value.typeId() != QMetaType::Bool) {
      return false;
    }
    command.boolValue = value.toBool();
    return true;
  }
  if (topic == QStringLiteral("audio/output/set")) {
    // An empty device selects the system default. Any other id must be in the listing.
    const QVariant device = payload.value(QStringLiteral("device"));
    if (device.typeId() != QMetaType::QString) {
      return false;
    }
    command.device = device.toString();
    return true;
  }

  reason = QStringLiteral("unknown_audio_topic");
  return false;
}

QString WebSocketServer::pairingResponseReason(PairingResponse response) {
  switch (response) {
    case PairingResponse::Answered:
      return QString();
    case PairingResponse::UnknownPrompt:
      return QStringLiteral("unknown_prompt");
    case PairingResponse::InvalidAnswer:
      return QStringLiteral("invalid_answer");
  }
  return QString();
}

bool WebSocketServer::parsePairingResponse(const QVariantMap& payload,
                                           PairingResponseRequest& request) {
  const QVariant idValue = payload.value(QStringLiteral("id"));
  const QVariant acceptValue = payload.value(QStringLiteral("accept"));
  request.id = idValue.toString();
  request.accepted = acceptValue.typeId() == QMetaType::Bool && acceptValue.toBool();
  request.answer = payload.value(QStringLiteral("answer")).toString();
  return idValue.typeId() == QMetaType::QString && !request.id.isEmpty() &&
         acceptValue.typeId() == QMetaType::Bool;
}

void WebSocketServer::handleAudioPublish(const QString& topic, const QVariantMap& payload) {
  // Audio control is publish-based, like bluetooth/*. Each topic takes one named
  // value. Invalid input is rejected here, before it reaches the router.
  AudioRouter* router = m_serviceManager->getAudioRouter();

  bool accepted = false;
  QString reason;

  AudioCommand command;
  if (!router) {
    reason = QStringLiteral("audio_unavailable");
  } else if (parseAudioCommand(topic, payload, command, reason)) {
    accepted = applyAudioCommand(*router, command, reason);
  }

  if (!accepted) {
    Logger::instance().warning(QString("[WebSocketServer] Audio command rejected: %1 (%2)")
                                   .arg(topic)
                                   .arg(reason));
    QVariantMap rejection;
    rejection[QStringLiteral("topic")] = topic;
    rejection[QStringLiteral("reason")] = reason;
    broadcastEvent(QStringLiteral("audio/command_rejected"), rejection);
    return;
  }

  broadcastEvent(QStringLiteral("audio/state"), router->stateSnapshot());
}

BluetoothManager* WebSocketServer::startedBluetoothManager() {
  if (!m_serviceManager->getBluetoothManager()) {
    m_serviceManager->startService(QStringLiteral("Bluetooth"));
  }
  BluetoothManager* manager = m_serviceManager->getBluetoothManager();
  connectBluetoothPairingSignals(manager);
  return manager;
}

void WebSocketServer::broadcastBluetoothState() {
  broadcastEvent(QStringLiteral("bluetooth/state"),
                 QVariantMap{{QStringLiteral("enabled"), m_pairingSignalsManager->isEnabled()},
                             {QStringLiteral("devices"),
                              bluetoothDeviceList(*m_pairingSignalsManager)}});
}

void WebSocketServer::connectBluetoothPairingSignals(BluetoothManager* manager) {
  // Connect once per manager. A restarted service calls this again, and connecting twice
  // would send every result twice.
  if (!manager || manager == m_pairingSignalsManager) {
    return;
  }
  m_pairingSignalsManager = manager;

  connect(manager, &BluetoothManager::enabledChanged, this,
          &WebSocketServer::broadcastBluetoothState);
  connect(manager, &BluetoothManager::devicesDiscovered, this,
          &WebSocketServer::broadcastBluetoothState);

  connect(manager, &BluetoothManager::connectionFailed, this,
          [this](const QString& address, const QString& error) {
            QString name;
            if (m_connectRequests.finish(address, name)) {
              broadcastConnectResult(address, name, false,
                                     error.isEmpty() ? QStringLiteral("Failed to connect Bluetooth device")
                                                     : error);
            }
          });
  connect(manager, &BluetoothManager::deviceConnected, this,
          [this, manager](const QString& address) {
            QString name;
            if (m_connectRequests.finish(address, name)) {
              broadcastConnectResult(address, name, true, QString());
              return;
            }
            // Connected by the device itself. Only an audio device becomes the audio output, so
            // other devices, such as keyboards, are not reported.
            for (const auto& device : manager->getDiscoveredDevices()) {
              if (device.address == address && device.type == BluetoothManager::DeviceType::AUDIO) {
                broadcastConnectResult(address, device.name, true, QString());
                return;
              }
            }
          });
  // Reported for any disconnect, including one the device starts itself, so clients stay in step.
  connect(manager, &BluetoothManager::deviceDisconnected, this, [this](const QString& address) {
    broadcastDisconnectResult(address, true, QString());
  });
  connect(manager, &BluetoothManager::disconnectionFailed, this,
          [this](const QString& address, const QString& error) {
            broadcastDisconnectResult(address, false,
                                      error.isEmpty()
                                          ? QStringLiteral("Failed to disconnect Bluetooth device")
                                          : error);
          });

  connect(manager, &BluetoothManager::devicePaired, this, [this](const QString& address) {
    QString name;
    m_pairRequests.finish(address, name);
    broadcastPairResult(address, name, true, QString());
  });
  connect(manager, &BluetoothManager::pairingFailed, this,
          [this](const QString& address, const QString& error) {
            QString name;
            m_pairRequests.finish(address, name);
            broadcastPairResult(address, name, false,
                                error.isEmpty() ? QStringLiteral("Failed to pair Bluetooth device")
                                                : error);
          });
  connect(manager, &BluetoothManager::pairingPromptRequested, this,
          [this](const PairingPrompt& prompt) {
            const QString name = m_pairRequests.nameOf(prompt.address);
            QVariantMap payload{
                {QStringLiteral("id"), prompt.id},
                {QStringLiteral("kind"), pairingPromptKindName(prompt.kind)},
                {QStringLiteral("address"), prompt.address},
                {QStringLiteral("name"), name.isEmpty() ? prompt.address : name},
                {QStringLiteral("timeout_seconds"),
                 static_cast<int>((prompt.deadlineMs - QDateTime::currentMSecsSinceEpoch()) / 1000)}};
            if (!prompt.passkey.isEmpty()) {
              payload[QStringLiteral("passkey")] = prompt.passkey;
            }
            broadcastEvent(QStringLiteral("bluetooth/pairing/request"), payload);
          });
  connect(manager, &BluetoothManager::pairingDisplayRequested, this,
          [this](const QString& address, const QString& code) {
            broadcastEvent(QStringLiteral("bluetooth/pairing/display"),
                           QVariantMap{{QStringLiteral("address"), address},
                                       {QStringLiteral("code"), code}});
          });
  connect(manager, &BluetoothManager::pairingPromptClosed, this, [this](const QString& id) {
    broadcastEvent(QStringLiteral("bluetooth/pairing/closed"),
                   QVariantMap{{QStringLiteral("id"), id}});
  });
}

void WebSocketServer::broadcastPairResult(const QString& address, const QString& name,
                                          bool success, const QString& error) {
  broadcastEvent(QStringLiteral("bluetooth/pair/result"),
                 QVariantMap{{QStringLiteral("success"), success},
                             {QStringLiteral("id"), address},
                             {QStringLiteral("address"), address},
                             {QStringLiteral("name"), name.isEmpty() ? address : name},
                             {QStringLiteral("error"), error}});
}

void WebSocketServer::broadcastConnectResult(const QString& address, const QString& name,
                                             bool success, const QString& error) {
  broadcastEvent(QStringLiteral("bluetooth/connect/result"),
                 QVariantMap{{QStringLiteral("success"), success},
                             {QStringLiteral("id"), address},
                             {QStringLiteral("address"), address},
                             {QStringLiteral("name"), name.isEmpty() ? address : name},
                             {QStringLiteral("error"), error}});
}

void WebSocketServer::broadcastDisconnectResult(const QString& address, bool success,
                                                const QString& error) {
  broadcastEvent(QStringLiteral("bluetooth/disconnect/result"),
                 QVariantMap{{QStringLiteral("success"), success},
                             {QStringLiteral("id"), address},
                             {QStringLiteral("address"), address},
                             {QStringLiteral("error"), error}});
}

void WebSocketServer::handlePairingResponse(BluetoothManager* manager,
                                            const QVariantMap& payload) {
  // Parse, then hand the answer to the agent, which checks it against the pending prompt.
  // The answer text is never logged.
  PairingResponseRequest request;
  if (!parsePairingResponse(payload, request)) {
    broadcastEvent(QStringLiteral("bluetooth/pairing/rejected"),
                   QVariantMap{{QStringLiteral("id"), payload.value(QStringLiteral("id")).toString()},
                               {QStringLiteral("reason"), QStringLiteral("invalid_payload")}});
    return;
  }

  const PairingResponse response =
      manager->respondToPairing(request.id, request.accepted, request.answer);
  if (response == PairingResponse::Answered) {
    return;  // bluetooth/pairing/closed follows when BlueZ has the answer
  }
  broadcastEvent(QStringLiteral("bluetooth/pairing/rejected"),
                 QVariantMap{{QStringLiteral("id"), request.id},
                             {QStringLiteral("reason"), pairingResponseReason(response)}});
}

void WebSocketServer::sendAudioStateTo(QWebSocket* client) const {
  if (!client) {
    return;
  }

  AudioRouter* router = m_serviceManager ? m_serviceManager->getAudioRouter() : nullptr;

  QJsonObject obj;
  obj["type"] = "event";
  obj["topic"] = "audio/state";
  obj["payload"] = QJsonObject::fromVariantMap(audioStateOrUnavailable(router));
  obj["timestamp"] = QDateTime::currentSecsSinceEpoch();
  client->sendTextMessage(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

void WebSocketServer::handleServiceCommand(QWebSocket* client, const QString& command,
                                           const QVariantMap& params) {
  if (!m_serviceManager) {
    Logger::instance().warning("[WebSocketServer] ServiceManager not available for command: " +
                               command);

    QJsonObject response;
    response["type"] = "service_response";
    response["command"] = command;
    response["success"] = false;
    response["error"] = "ServiceManager not available";
    client->sendTextMessage(QJsonDocument(response).toJson(QJsonDocument::Compact));
    return;
  }

  Logger::instance().info(QString("[WebSocketServer] Handling service command: %1").arg(command));

  QJsonObject response;
  response["type"] = "service_response";
  response["command"] = command;
  bool success = false;
  QString error;

  if (command == "reload_services") {
    m_serviceManager->reloadServices();
    success = true;
    Logger::instance().info("[WebSocketServer] Services reloaded via WebSocket command");
  } else if (command == "start_service") {
    QString serviceName = params.value("service").toString();
    if (!serviceName.isEmpty()) {
      success = m_serviceManager->startService(serviceName);
      Logger::instance().info(QString("[WebSocketServer] Start service '%1': %2")
                                  .arg(serviceName)
                                  .arg(success ? "success" : "failed"));
    } else {
      error = "Missing 'service' parameter";
    }
  } else if (command == "stop_service") {
    QString serviceName = params.value("service").toString();
    if (!serviceName.isEmpty()) {
      success = m_serviceManager->stopService(serviceName);
      Logger::instance().info(QString("[WebSocketServer] Stop service '%1': %2")
                                  .arg(serviceName)
                                  .arg(success ? "success" : "failed"));
    } else {
      error = "Missing 'service' parameter";
    }
  } else if (command == "restart_service") {
    QString serviceName = params.value("service").toString();
    if (!serviceName.isEmpty()) {
      success = m_serviceManager->restartService(serviceName);
      Logger::instance().info(QString("[WebSocketServer] Restart service '%1': %2")
                                  .arg(serviceName)
                                  .arg(success ? "success" : "failed"));
    } else {
      error = "Missing 'service' parameter";
    }
  } else if (command == "get_running_services") {
    QStringList services = m_serviceManager->getRunningServices();
    response["services"] = QJsonArray::fromStringList(services);
    success = true;
    Logger::instance().info(
        QString("[WebSocketServer] Running services query: %1").arg(services.join(", ")));
  } else if (command == "get_android_auto_usb_vendor_filters") {
    const QStringList allowList = normaliseVendorFilterList(
        ConfigService::instance().get("core.android_auto.usb.vendor_allow_list", QVariant()));
    const QStringList denyList = normaliseVendorFilterList(
        ConfigService::instance().get("core.android_auto.usb.vendor_deny_list", QVariant()));

    response["vendor_allow_list"] = QJsonArray::fromStringList(allowList);
    response["vendor_deny_list"] = QJsonArray::fromStringList(denyList);
    response["allow_list_enabled"] = !allowList.isEmpty();
    response["allow_list_count"] = allowList.size();
    response["deny_list_count"] = denyList.size();
    success = true;

    Logger::instance().info(
        QString("[WebSocketServer] Android Auto USB vendor filters queried: allow=%1 deny=%2")
            .arg(allowList.join(", "))
            .arg(denyList.join(", ")));
  } else {
    error = "Unknown command: " + command;
    Logger::instance().warning("[WebSocketServer] " + error);
  }

  response["success"] = success;
  if (!error.isEmpty()) {
    response["error"] = error;
  }
  response["timestamp"] = QDateTime::currentSecsSinceEpoch();

  client->sendTextMessage(QJsonDocument(response).toJson(QJsonDocument::Compact));
}

void WebSocketServer::handleAdminApiRequest(QWebSocket* client, const QJsonObject& request) {
  if (!client) {
    return;
  }

  const QString requestId = request.value(QStringLiteral("id")).toString();
  const QString method = request.value(QStringLiteral("method")).toString().toUpper();
  const QString path = request.value(QStringLiteral("path")).toString();
  const QHostAddress peerAddress = client->peerAddress();

  if (!peerAddress.isLoopback()) {
    Logger::instance().warning(
        QString("[WebSocketServer] Rejected non-local admin_api request from %1")
            .arg(peerAddress.toString()));
    sendAdminApiResponse(client, requestId, false, 403, path, QJsonObject(),
                         QStringLiteral("admin_api_localhost_only"));
    return;
  }

  int statusCode = 500;
  QJsonObject responseBody;
  processAdminRoute(method, path, request.value(QStringLiteral("body")).toObject(), statusCode,
                    responseBody);

  const bool ok = statusCode >= 200 && statusCode < 300;
  sendAdminApiResponse(client, requestId, ok, statusCode, path, responseBody,
                       ok ? QString() : QStringLiteral("admin_api_request_failed"));
}

void WebSocketServer::processAdminRoute(const QString& method, const QString& path,
                                        const QJsonObject& body, int& statusCode,
                                        QJsonObject& responseBody) {
  if (!m_serviceManager) {
    statusCode = 503;
    responseBody[QStringLiteral("error")] = QStringLiteral("service_manager_unavailable");
    return;
  }

  if (method == QStringLiteral("GET") && path == QStringLiteral("/admin/v1/status")) {
    const QStringList runningServices = m_serviceManager->getRunningServices();
    responseBody[QStringLiteral("running_services")] = QJsonArray::fromStringList(runningServices);
    responseBody[QStringLiteral("service_count")] = runningServices.size();
    responseBody[QStringLiteral("websocket_secure_mode")] = m_secureModeEnabled;
    responseBody[QStringLiteral("android_auto_connected")] =
        m_serviceManager->getAndroidAutoService() && m_serviceManager->getAndroidAutoService()->isConnected();
    responseBody[QStringLiteral("client_contract")] =
        QJsonObject{{QStringLiteral("require_hello"), m_requireClientHello},
                    {QStringLiteral("required_protocol_version"), m_requiredClientProtocolVersion},
                    {QStringLiteral("min_client_major"), m_minClientVersionMajor},
                    {QStringLiteral("require_android_auto_capability"),
                     m_requireAndroidAutoCapability}};

    QJsonArray connectedClients;
    for (QWebSocket* client : m_clients) {
      if (!client) {
        continue;
      }

      connectedClients.append(
          QJsonObject{{QStringLiteral("peer"), client->peerAddress().toString()},
                      {QStringLiteral("hello_received"),
                       m_clientHelloReceived.value(client, false)},
                      {QStringLiteral("client_kind"),
                       m_clientKind.value(client, QStringLiteral("unknown"))},
                      {QStringLiteral("client_version"), m_clientVersion.value(client, QString())},
                      {QStringLiteral("client_protocol_version"),
                       m_clientProtocolVersion.value(client, 0)},
                      {QStringLiteral("capabilities"),
                       QJsonArray::fromStringList(
                           QStringList(m_clientCapabilities.value(client, QSet<QString>()).values()))}});
    }
    responseBody[QStringLiteral("connected_clients")] = connectedClients;
    statusCode = 200;
    return;
  }

  if (method == QStringLiteral("GET") && path == QStringLiteral("/admin/v1/config")) {
    const QVariant coreConfig = ConfigService::instance().get(QStringLiteral("core"), QVariantMap());
    const QVariant uiConfig = ConfigService::instance().get(QStringLiteral("ui"), QVariantMap());
    responseBody[QStringLiteral("core")] = QJsonObject::fromVariantMap(coreConfig.toMap());
    responseBody[QStringLiteral("ui")] = QJsonObject::fromVariantMap(uiConfig.toMap());
    statusCode = 200;
    return;
  }

  if (method == QStringLiteral("POST") && path == QStringLiteral("/admin/v1/config/set")) {
    const QString key = body.value(QStringLiteral("key")).toString().trimmed();
    if (key.isEmpty()) {
      statusCode = 400;
      responseBody[QStringLiteral("error")] = QStringLiteral("missing_key");
      return;
    }

    if (!body.contains(QStringLiteral("value"))) {
      statusCode = 400;
      responseBody[QStringLiteral("error")] = QStringLiteral("missing_value");
      return;
    }

    const QVariant value = body.value(QStringLiteral("value")).toVariant();
    ConfigService::instance().set(key, value);

    bool persisted = false;
    const bool persist = body.value(QStringLiteral("persist")).toBool(false);
    if (persist) {
      const QString configPath = ConfigService::instance().loadedFilePath();
      if (!configPath.isEmpty()) {
        persisted = ConfigService::instance().save(configPath);
      }
    }

    responseBody[QStringLiteral("updated_key")] = key;
    responseBody[QStringLiteral("persist_requested")] = persist;
    responseBody[QStringLiteral("persisted")] = persisted;
    statusCode = 200;
    return;
  }

  if (method == QStringLiteral("POST") && path == QStringLiteral("/admin/v1/services/reload")) {
    m_serviceManager->reloadServices();
    responseBody[QStringLiteral("result")] = QStringLiteral("reloaded");
    statusCode = 200;
    return;
  }

  if (method == QStringLiteral("POST") && path.startsWith(QStringLiteral("/admin/v1/services/"))) {
    const QString serviceSuffix = path.mid(QStringLiteral("/admin/v1/services/").size());
    const QStringList parts = serviceSuffix.split('/', Qt::SkipEmptyParts);
    if (parts.size() != 2) {
      statusCode = 404;
      responseBody[QStringLiteral("error")] = QStringLiteral("unknown_route");
      return;
    }

    const QString serviceName = parts.at(0);
    const QString action = parts.at(1);
    bool success = false;

    if (action == QStringLiteral("start")) {
      success = m_serviceManager->startService(serviceName);
    } else if (action == QStringLiteral("stop")) {
      success = m_serviceManager->stopService(serviceName);
    } else if (action == QStringLiteral("restart")) {
      success = m_serviceManager->restartService(serviceName);
    } else {
      statusCode = 404;
      responseBody[QStringLiteral("error")] = QStringLiteral("unknown_service_action");
      return;
    }

    responseBody[QStringLiteral("service")] = serviceName;
    responseBody[QStringLiteral("action")] = action;
    responseBody[QStringLiteral("success")] = success;
    statusCode = success ? 200 : 409;
    return;
  }

  if (method == QStringLiteral("GET") &&
      path == QStringLiteral("/admin/v1/android-auto/usb-filters")) {
    const QStringList allowList = normaliseVendorFilterList(
        ConfigService::instance().get("core.android_auto.usb.vendor_allow_list", QVariant()));
    const QStringList denyList = normaliseVendorFilterList(
        ConfigService::instance().get("core.android_auto.usb.vendor_deny_list", QVariant()));

    responseBody[QStringLiteral("vendor_allow_list")] = QJsonArray::fromStringList(allowList);
    responseBody[QStringLiteral("vendor_deny_list")] = QJsonArray::fromStringList(denyList);
    responseBody[QStringLiteral("allow_list_enabled")] = !allowList.isEmpty();
    statusCode = 200;
    return;
  }

  statusCode = 404;
  responseBody[QStringLiteral("error")] = QStringLiteral("unknown_route");
}

void WebSocketServer::sendAdminApiResponse(QWebSocket* client, const QString& requestId, bool ok,
                                           int statusCode, const QString& path,
                                           const QJsonObject& body,
                                           const QString& error) const {
  if (!client) {
    return;
  }

  QJsonObject response;
  response[QStringLiteral("type")] = QStringLiteral("admin_api_response");
  response[QStringLiteral("id")] = requestId;
  response[QStringLiteral("ok")] = ok;
  response[QStringLiteral("status")] = statusCode;
  response[QStringLiteral("path")] = path;
  response[QStringLiteral("body")] = body;
  response[QStringLiteral("timestamp")] = QDateTime::currentSecsSinceEpoch();
  if (!error.isEmpty()) {
    response[QStringLiteral("error")] = error;
  }

  client->sendTextMessage(QJsonDocument(response).toJson(QJsonDocument::Compact));
}

void WebSocketServer::broadcastEvent(const QString& topic, const QVariantMap& payload) {
  const bool isMediaTopic = topic.startsWith(QStringLiteral("android-auto/media/"));
  if (isMediaTopic) {
    Logger::instance().debug(QString("[WebSocketServer] broadcastEvent media topic=%1 clients=%2")
                                 .arg(topic)
                                 .arg(m_clients.size()));
  } else {
    Logger::instance().info(
        QString("[WebSocketServer] broadcastEvent called - Topic: %1").arg(topic));
    Logger::instance().debug(
        QString("[WebSocketServer] Payload keys: %1").arg(payload.keys().join(", ")));
  }

  QJsonObject obj;
  obj["type"] = "event";
  obj["topic"] = topic;
  obj["payload"] = QJsonObject::fromVariantMap(payload);
  obj["timestamp"] = QDateTime::currentSecsSinceEpoch();

  QJsonDocument doc(obj);
  QString message = doc.toJson(QJsonDocument::Compact);
  if (isMediaTopic) {
    Logger::instance().debug(
        QString("[WebSocketServer] Media message prepared bytes=%1").arg(message.size()));
  } else {
    Logger::instance().debug(
        QString("[WebSocketServer] Number of connected clients: %1").arg(m_clients.size()));
  }

  for (auto* client : std::as_const(m_clients)) {
    bool shouldSend = false;
    if (!isMediaTopic) {
      Logger::instance().debug(QString("[WebSocketServer] Checking subscriptions for client %1")
                                   .arg(m_clients.indexOf(client)));
    }

    for (const QString& subscription : std::as_const(m_subscriptions[client])) {
      if (!isMediaTopic) {
        Logger::instance().debug(
            QString("[WebSocketServer]   Subscription pattern: %1, Topic: %2, Match: %3")
                .arg(subscription)
                .arg(topic)
                .arg(topicMatches(topic, subscription) ? "YES" : "NO"));
      }
      if (topicMatches(topic, subscription)) {
        shouldSend = true;
        break;
      }
    }

    if (shouldSend) {
      if (!isMediaTopic) {
        Logger::instance().info(
            QString("[WebSocketServer] Sending event to client (matched subscription)"));
      }
      client->sendTextMessage(message);
    } else if (!isMediaTopic) {
      Logger::instance().debug(QString("[WebSocketServer] Client has no matching subscription"));
    }
  }
}

auto WebSocketServer::hasAnySubscriberForTopic(const QString& topic) const -> bool {
  for (auto* client : std::as_const(m_clients)) {
    const QStringList clientSubscriptions = m_subscriptions.value(client);
    for (const QString& subscription : clientSubscriptions) {
      if (topicMatches(topic, subscription)) {
        return true;
      }
    }
  }
  return false;
}

bool WebSocketServer::topicMatches(const QString& topic, const QString& pattern) const {
  // Handle exact match
  if (topic == pattern) {
    return true;
  }

  // Handle wildcard '*' - matches everything
  if (pattern == "*") {
    return true;
  }

  // Handle pattern with wildcard like 'test/*'
  if (pattern.endsWith("/*")) {
    QString prefix = pattern.left(pattern.length() - 2);
    return topic.startsWith(prefix + "/");
  }

  // Handle MQTT-style '#' wildcard - matches everything including nested levels
  if (pattern.endsWith("/#")) {
    QString prefix = pattern.left(pattern.length() - 2);
    return topic.startsWith(prefix + "/");
  }

  return false;
}

void WebSocketServer::onScanTimeout() {
  Logger::instance().info("[WebSocketServer] Bluetooth scan timeout reached, stopping discovery");
  if (m_cachedBluetoothManager) {
    m_cachedBluetoothManager->stopDiscovery();
    m_cachedBluetoothManager = nullptr;
  }
  broadcastEvent(QStringLiteral("bluetooth/scan/stopped"),
                 QVariantMap{{QStringLiteral("success"), true},
                             {QStringLiteral("discovering"), false},
                             {QStringLiteral("timeout"), true},
                             {QStringLiteral("error"), QString()}});
}

void WebSocketServer::setupAndroidAutoConnections() {
  if (!m_serviceManager) {
    Logger::instance().warning(
        "[WebSocketServer] ServiceManager not set, cannot setup Android Auto connections");
    return;
  }

  AndroidAutoService* aaService = m_serviceManager->getAndroidAutoService();
  if (!aaService) {
    Logger::instance().warning(
        "[WebSocketServer] Android Auto service not available - will not broadcast Android Auto "
        "events");
    return;
  }

  Logger::instance().info(
      "[WebSocketServer] Setting up Android Auto service signal connections...");

  // Connect Android Auto service signals to WebSocket broadcast methods
  connect(aaService, &AndroidAutoService::connectionStateChanged, this,
          [this](AndroidAutoService::ConnectionState state) {
            onAndroidAutoStateChanged(static_cast<int>(state));
          });
  connect(aaService, &AndroidAutoService::connected, this,
          [this](const AndroidAutoService::AndroidDevice& device) {
            QVariantMap deviceMap;
            deviceMap["serial_number"] = device.serialNumber;
            deviceMap["manufacturer"] = device.manufacturer;
            deviceMap["model"] = device.model;
            deviceMap["android_version"] = device.androidVersion;
            deviceMap["connected"] = device.connected;
            onAndroidAutoConnected(deviceMap);
          });
  connect(aaService, &AndroidAutoService::deviceFound, this,
          [this](const AndroidAutoService::AndroidDevice& device) {
            QVariantMap deviceMap;
            deviceMap["serial_number"] = device.serialNumber;
            deviceMap["manufacturer"] = device.manufacturer;
            deviceMap["model"] = device.model;
            deviceMap["android_version"] = device.androidVersion;
            deviceMap["connected"] = device.connected;
            onAndroidAutoDeviceFound(deviceMap);
          });
  connect(aaService, &AndroidAutoService::disconnected, this,
          &WebSocketServer::onAndroidAutoDisconnected);
  connect(aaService, &AndroidAutoService::errorOccurred, this,
          &WebSocketServer::onAndroidAutoError);
  connect(aaService, &AndroidAutoService::videoFrameReady, this,
          &WebSocketServer::onAndroidAutoVideoFrameReady);
  connect(aaService, &AndroidAutoService::videoEncodedFrameReady, this,
          [this](int width, int height, const QByteArray& frameData) {
            if (frameData.isEmpty()) {
              return;
            }

            const QByteArray parameterSets = extractH264ParameterSets(frameData);
            if (!parameterSets.isEmpty()) {
              m_h264ParameterSets = parameterSets;
            }

            if (!hasAnySubscriberForTopic(QStringLiteral("android-auto/media/video-frame"))) {
              return;
            }
            if (!m_videoFrameTimer.isValid()) {
              m_videoFrameTimer.start();
            }
            const qint64 nowMs = m_videoFrameTimer.elapsed();
            // Always forward the first H.264 access/config unit.  With a fresh
            // timer, nowMs can be less than m_videoFrameIntervalMs, which used
            // to drop the first SPS/PPS payload and leave the UI decoder
            // waiting indefinitely for parameter sets.
            const bool firstH264Broadcast = (m_h264BroadcastCount == 0);
            if (!firstH264Broadcast &&
                (nowMs - m_lastVideoFrameBroadcastMs) < m_videoFrameIntervalMs) {
              return;
            }
            m_lastVideoFrameBroadcastMs = nowMs;

            ++m_h264BroadcastCount;
            if (m_h264BroadcastCount == 1 || (m_h264BroadcastCount % 30) == 0) {
              Logger::instance().info(
                  QString("[WebSocketServer] H.264 broadcast: count=%1 sourceBytes=%2 throttleMs=%3")
                      .arg(m_h264BroadcastCount)
                      .arg(frameData.size())
                      .arg(m_videoFrameIntervalMs));
            }

            QByteArray broadcastFrame = frameData;
            if (parameterSets.isEmpty() && !m_h264ParameterSets.isEmpty()) {
              broadcastFrame.prepend(m_h264ParameterSets);
              if (!m_loggedH264ParameterSetReplay) {
                m_loggedH264ParameterSetReplay = true;
                Logger::instance().info(
                    "[WebSocketServer] Replaying cached H.264 SPS/PPS before late slice frame");
              }
            }

            QVariantMap payload;
            payload["width"] = width;
            payload["height"] = height;
            payload["encoding"] = "h264-base64";
            payload["sequence"] = static_cast<qulonglong>(++m_videoFrameSequence);
            payload["data"] = QString::fromLatin1(broadcastFrame.toBase64());
            broadcastEvent("android-auto/media/video-frame", payload);
          });
  connect(aaService, &AndroidAutoService::audioFrameRouted, this,
          &WebSocketServer::onAndroidAutoAudioFrameRouted);
  connect(aaService, &AndroidAutoService::audioStateChanged, this, [this]() {
    AudioRouter* router = m_serviceManager ? m_serviceManager->getAudioRouter() : nullptr;
    if (router) {
      broadcastEvent(QStringLiteral("audio/state"), router->stateSnapshot());
    }
  });
  connect(aaService, &AndroidAutoService::projectionStatusChanged, this,
          &WebSocketServer::onAndroidAutoProjectionStatus);
    connect(aaService, &AndroidAutoService::webRtcSignalingMessage, this,
      [this](const QString& topic, const QVariantMap& payload) {
        broadcastEvent(topic, payload);
      });

  Logger::instance().info("[WebSocketServer] Android Auto service connections setup");
}

void WebSocketServer::onAndroidAutoStateChanged(int state) {
  Logger::instance().info(QString("[WebSocketServer] Android Auto state changed: %1").arg(state));

  if (state == static_cast<int>(AndroidAutoService::ConnectionState::CONNECTED)) {
    m_lastConnectedStateMs = QDateTime::currentMSecsSinceEpoch();
  } else if (state == static_cast<int>(AndroidAutoService::ConnectionState::DISCONNECTED) ||
             state == static_cast<int>(AndroidAutoService::ConnectionState::ERROR)) {
    m_lastConnectedStateMs = 0;
  }

  QVariantMap payload;
  payload["state"] = state;

  // Convert state enum to string
  static const QStringList stateNames = {"DISCONNECTED",   "SEARCHING", "CONNECTING",
                                         "AUTHENTICATING", "SECURING",  "CONNECTED",
                                         "DISCONNECTING",  "ERROR"};

  if (state >= 0 && state < stateNames.size()) {
    payload["stateName"] = stateNames[state];
    Logger::instance().info(
        QString("[WebSocketServer] Broadcasting state: %1").arg(stateNames[state]));
  }

  broadcastEvent("android-auto/status/state-changed", payload);
}

void WebSocketServer::onAndroidAutoConnected(const QVariantMap& device) {
  QVariantMap payload;
  payload["device"] = device;
  payload["connected"] = true;
  broadcastEvent("android-auto/status/connected", payload);
}

void WebSocketServer::onAndroidAutoDeviceFound(const QVariantMap& device) {
  QVariantMap payload;
  payload["device"] = device;
  broadcastEvent("android-auto/status/device-found", payload);
}

void WebSocketServer::onAndroidAutoDisconnected() {
  m_h264ParameterSets.clear();
  m_loggedH264ParameterSetReplay = false;
  QVariantMap payload;
  payload["connected"] = false;
  broadcastEvent("android-auto/status/disconnected", payload);
}

void WebSocketServer::onAndroidAutoError(const QString& error) {
  QVariantMap payload;
  payload["error"] = error;
  broadcastEvent("android-auto/status/error", payload);
}

void WebSocketServer::onAndroidAutoVideoFrameReady(int width, int height,
                                                   const QByteArray& frameData) {
  if (width <= 0 || height <= 0 || frameData.isEmpty()) {
    return;
  }

  const int size = frameData.size();
  const qint64 requiredRgbaBytes = static_cast<qint64>(width) * static_cast<qint64>(height) * 4;
  if (requiredRgbaBytes <= 0 || static_cast<qint64>(size) < requiredRgbaBytes) {
    Logger::instance().warning(
        QString("[WebSocketServer] Dropping invalid RGBA frame: expected>=%1 bytes, got=%2 "
                "(%3x%4)")
            .arg(requiredRgbaBytes)
            .arg(size)
            .arg(width)
            .arg(height));
    return;
  }

  if (!hasAnySubscriberForTopic(QStringLiteral("android-auto/media/video-frame"))) {
    return;
  }

  if (!m_videoFrameTimer.isValid()) {
    m_videoFrameTimer.start();
  }

  const qint64 nowMs = m_videoFrameTimer.elapsed();
  if ((nowMs - m_lastVideoFrameBroadcastMs) < m_videoFrameIntervalMs) {
    return;
  }
  m_lastVideoFrameBroadcastMs = nowMs;

  QImage frame(reinterpret_cast<const uchar*>(frameData.constData()), width, height,
               QImage::Format_RGBA8888);
  QImage frameCopy = frame.copy();
  if (frameCopy.isNull()) {
    return;
  }

  QByteArray jpegBytes;
  QBuffer buffer(&jpegBytes);
  if (!buffer.open(QIODevice::WriteOnly)) {
    return;
  }
  if (!frameCopy.save(&buffer, "JPG", 70)) {
    return;
  }

  QVariantMap payload;
  payload["width"] = width;
  payload["height"] = height;
  payload["encoding"] = "jpeg-base64";
  payload["sequence"] = static_cast<qulonglong>(++m_videoFrameSequence);
  payload["data"] = QString::fromLatin1(jpegBytes.toBase64());
  broadcastEvent("android-auto/media/video-frame", payload);
}

void WebSocketServer::onAndroidAutoAudioFrameRouted(const QString& stream, int sampleRate,
                                                    int channels, const QByteArray& data) {
  if (data.isEmpty()) {
    return;
  }

  if (!hasAnySubscriberForTopic(QStringLiteral("android-auto/media/audio-chunk"))) {
    return;
  }

  // Each frame is one stream as played. The stream and format are included so a
  // subscriber does not have to assume one layout for all of them.
  QVariantMap payload;
  payload["encoding"] = "pcm_s16le_base64";
  payload["stream"] = stream;
  payload["sampleRate"] = sampleRate;
  payload["channels"] = channels;
  payload["sequence"] = static_cast<qulonglong>(++m_audioChunkSequence);
  payload["data"] = QString::fromLatin1(data.toBase64());
  broadcastEvent("android-auto/media/audio-chunk", payload);
}

void WebSocketServer::onAndroidAutoProjectionStatus(const QJsonObject& status) {
  QJsonObject statusWithTransport = status;
  if (m_serviceManager) {
  AndroidAutoService* aaService = m_serviceManager->getAndroidAutoService();
  if (aaService) {
    statusWithTransport.insert(QStringLiteral("video_transport_mode"),
                 videoTransportModeToString(aaService->getVideoTransportMode()));
  }
  }

  const bool previousAvailable = m_hasProjectionStatus;
  const bool projectionReady = statusWithTransport.value(QStringLiteral("projection_ready")).toBool(false);
  const bool controlVersionReceived =
    statusWithTransport.value(QStringLiteral("control_version_received")).toBool(false);
  const bool videoReady = statusWithTransport.value(QStringLiteral("video_ready")).toBool(false);
  const bool mediaAudioReady =
    statusWithTransport.value(QStringLiteral("media_audio_ready")).toBool(false);
  const bool serviceDiscoveryCompleted =
    statusWithTransport.value(QStringLiteral("service_discovery_completed")).toBool(false);
  const QString connectionStateName =
    statusWithTransport.value(QStringLiteral("connection_state_name")).toString();
  const QString reason = statusWithTransport.value(QStringLiteral("reason")).toString();
  const QString videoTransportMode =
    statusWithTransport.value(QStringLiteral("video_transport_mode")).toString();

  bool changed = !previousAvailable;
  if (previousAvailable) {
    auto boolChanged = [this, &status](const QString& key) {
      return m_lastProjectionStatus.value(key) != status.value(key);
    };
    changed = boolChanged(QStringLiteral("projection_ready")) ||
              boolChanged(QStringLiteral("control_version_received")) ||
              boolChanged(QStringLiteral("video_ready")) ||
              boolChanged(QStringLiteral("media_audio_ready")) ||
              boolChanged(QStringLiteral("service_discovery_completed")) ||
              boolChanged(QStringLiteral("video_transport_mode")) ||
              boolChanged(QStringLiteral("connection_state_name")) ||
              boolChanged(QStringLiteral("reason"));
  }

  if (changed) {
    Logger::instance().info(
        QString("[WebSocketServer] channel-status values: state=%1 projection_ready=%2 "
                "control_version_received=%3 video_ready=%4 media_audio_ready=%5 "
                "video_transport_mode=%6 service_discovery_completed=%7 reason=%8")
            .arg(connectionStateName)
            .arg(projectionReady ? "true" : "false")
            .arg(controlVersionReceived ? "true" : "false")
            .arg(videoReady ? "true" : "false")
            .arg(mediaAudioReady ? "true" : "false")
            .arg(videoTransportMode)
            .arg(serviceDiscoveryCompleted ? "true" : "false")
            .arg(reason));
  }

  m_lastProjectionStatus = statusWithTransport;
  m_hasProjectionStatus = true;

  broadcastEvent("android-auto/status/channel-status", statusWithTransport.toVariantMap());
}

bool WebSocketServer::validateMessage(const QJsonObject& obj, QString& error) const {
  static const QSet<QString> allowedTypes = {
      QStringLiteral("subscribe"), QStringLiteral("unsubscribe"), QStringLiteral("publish"),
  QStringLiteral("service_command"), QStringLiteral("admin_api"),
  QStringLiteral("client_hello")};

  const QString type = obj.value("type").toString();
  if (type.isEmpty() || !allowedTypes.contains(type)) {
    error = QStringLiteral("invalid_type");
    return false;
  }

  // Validate required fields for each type
  if (type == "subscribe" || type == "unsubscribe" || type == "publish") {
    if (!obj.contains("topic") || obj.value("topic").toString().isEmpty()) {
      error = QStringLiteral("missing_topic");
      return false;
    }
  }

  if (type == "publish") {
    if (!obj.contains("payload") || !obj.value("payload").isObject()) {
      error = QStringLiteral("invalid_payload");
      return false;
    }
  }

  if (type == "client_hello") {
    if (!obj.contains(QStringLiteral("payload")) || !obj.value(QStringLiteral("payload")).isObject()) {
      error = QStringLiteral("invalid_payload");
      return false;
    }
  }

  if (type == "service_command") {
    if (!obj.contains("command") || obj.value("command").toString().isEmpty()) {
      error = QStringLiteral("missing_command");
      return false;
    }
    if (!obj.contains("params") || !obj.value("params").isObject()) {
      error = QStringLiteral("missing_params");
      return false;
    }
  }

  if (type == "admin_api") {
    const QString method = obj.value(QStringLiteral("method")).toString();
    const QString path = obj.value(QStringLiteral("path")).toString();
    if (method.isEmpty()) {
      error = QStringLiteral("missing_method");
      return false;
    }
    if (path.isEmpty()) {
      error = QStringLiteral("missing_path");
      return false;
    }
    if (obj.contains(QStringLiteral("body")) && !obj.value(QStringLiteral("body")).isObject()) {
      error = QStringLiteral("invalid_body");
      return false;
    }
  }

  return true;
}

bool WebSocketServer::validateServiceCommand(const QString& command, QString& error) const {
  static const QSet<QString> allowedCommands = {
      QStringLiteral("reload_services"),
      QStringLiteral("start_service"),
      QStringLiteral("stop_service"),
      QStringLiteral("restart_service"),
      QStringLiteral("get_running_services"),
      QStringLiteral("get_android_auto_usb_vendor_filters")};

  if (!allowedCommands.contains(command)) {
    error = QStringLiteral("unauthorised_command");
    return false;
  }
  return true;
}

void WebSocketServer::sendError(QWebSocket* client, const QString& message) const {
  if (!client) {
    return;
  }

  QJsonObject errorObj;
  errorObj["type"] = "error";
  errorObj["message"] = message;
  QJsonDocument doc(errorObj);
  client->sendTextMessage(doc.toJson(QJsonDocument::Compact));
  Logger::instance().debug(QString("[WebSocketServer] Sent error to client: %1").arg(message));
}

void WebSocketServer::handleUnsubscribe(QWebSocket* client, const QString& topic) {
  if (!m_subscriptions.contains(client)) {
    Logger::instance().warning("[WebSocketServer] Unsubscribe from unknown client");
    sendError(client, QStringLiteral("client_not_found"));
    return;
  }

  if (!m_subscriptions[client].contains(topic)) {
    Logger::instance().debug(QString("[WebSocketServer] Client not subscribed to: %1").arg(topic));
    sendError(client, QStringLiteral("not_subscribed"));
    return;
  }

  m_subscriptions[client].removeOne(topic);
  Logger::instance().info(
      QString("[WebSocketServer] Client unsubscribed from topic: %1").arg(topic));
}

void WebSocketServer::enableSecureMode(const QString& certificatePath, const QString& keyPath) {
  // Load SSL certificate and key
  QFile certFile(certificatePath);
  QFile keyFile(keyPath);

  if (!certFile.exists()) {
    Logger::instance().error(QString("SSL certificate not found: %1").arg(certificatePath));
    return;
  }

  if (!keyFile.exists()) {
    Logger::instance().error(QString("SSL key not found: %1").arg(keyPath));
    return;
  }

  if (!certFile.open(QIODevice::ReadOnly)) {
    Logger::instance().error(QString("Failed to open SSL certificate: %1").arg(certificatePath));
    return;
  }

  if (!keyFile.open(QIODevice::ReadOnly)) {
    Logger::instance().error(QString("Failed to open SSL key: %1").arg(keyPath));
    certFile.close();
    return;
  }

  QSslCertificate certificate(&certFile, QSsl::Pem);
  QSslKey sslKey(&keyFile, QSsl::Rsa, QSsl::Pem);

  certFile.close();
  keyFile.close();

  if (certificate.isNull()) {
    Logger::instance().error("SSL certificate is invalid");
    return;
  }

  if (sslKey.isNull()) {
    Logger::instance().error("SSL key is invalid");
    return;
  }

  // Close the current non-secure server
  m_server->close();
  delete m_server;

  // Create secure server
  m_server = new QWebSocketServer("CrankshaftCore", QWebSocketServer::SecureMode, this);

  // Configure SSL
  QSslConfiguration sslConfiguration;
  sslConfiguration.setLocalCertificate(certificate);
  sslConfiguration.setPrivateKey(sslKey);
  sslConfiguration.setProtocol(QSsl::TlsV1_3OrLater);
  m_server->setSslConfiguration(sslConfiguration);

  // Listen on the secure port (typically 9003 for wss)
  quint16 securePort = 9003;
  if (m_server->listen(QHostAddress::Any, securePort)) {
    Logger::instance().info(
        QString("WebSocket secure server (wss://) listening on port %1").arg(securePort));
    m_secureModeEnabled = true;
    m_certificatePath = certificatePath;
    m_keyPath = keyPath;
    connect(m_server, &QWebSocketServer::newConnection, this, &WebSocketServer::onNewConnection);
  } else {
    Logger::instance().error(QString("Failed to start secure WebSocket server on port %1: %2")
                                 .arg(securePort)
                                 .arg(m_server->errorString()));
  }
}

bool WebSocketServer::isSecureModeEnabled() const {
  return m_secureModeEnabled;
}
