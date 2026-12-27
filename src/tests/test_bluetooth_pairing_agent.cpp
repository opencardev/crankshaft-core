#include <gtest/gtest.h>

#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QString>

#include "hal/wireless/BluetoothPairingAgent.h"

namespace {

constexpr auto kDevicePath = "/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF";

// BlueZ calls the agent with a method call; the adaptor holds the reply open until respond().
QDBusMessage blueZCall(const char* method) {
  return QDBusMessage::createMethodCall(QStringLiteral("org.bluez"),
                                        QString::fromLatin1(kDevicePath),
                                        QStringLiteral("org.bluez.Agent1"),
                                        QString::fromLatin1(method));
}

// Captures the last prompt the agent asked the user.
struct PromptCapture {
  QString id;
  PairingPromptKind kind = PairingPromptKind::Pin;
  QString passkey;
  int count = 0;
};

}  // namespace

TEST(BluetoothPairingAgentTest, PinPromptRejectsEmptyAnswerAndKeepsPromptOpen) {
  BluetoothPairingAgent agent;
  auto* adaptor = agent.findChild<BluetoothAgentAdaptor*>();
  ASSERT_NE(adaptor, nullptr);

  PromptCapture capture;
  QObject::connect(&agent, &BluetoothPairingAgent::promptRequested,
                   [&capture](const PairingPrompt& prompt) {
                     capture.id = prompt.id;
                     capture.kind = prompt.kind;
                     ++capture.count;
                   });

  adaptor->RequestPinCode(QDBusObjectPath(QString::fromLatin1(kDevicePath)),
                          blueZCall("RequestPinCode"));
  ASSERT_EQ(capture.count, 1);
  EXPECT_EQ(capture.kind, PairingPromptKind::Pin);

  // An invalid answer is refused, and the prompt stays open so the user can correct it.
  EXPECT_EQ(agent.respond(capture.id, true, QString()), PairingResponse::InvalidAnswer);
  EXPECT_EQ(agent.respond(capture.id, true, QStringLiteral("0000")), PairingResponse::Answered);
}

TEST(BluetoothPairingAgentTest, AnsweredPromptCannotBeAnsweredTwice) {
  BluetoothPairingAgent agent;
  auto* adaptor = agent.findChild<BluetoothAgentAdaptor*>();
  ASSERT_NE(adaptor, nullptr);

  PromptCapture capture;
  QObject::connect(&agent, &BluetoothPairingAgent::promptRequested,
                   [&capture](const PairingPrompt& prompt) { capture.id = prompt.id; });

  adaptor->RequestPinCode(QDBusObjectPath(QString::fromLatin1(kDevicePath)),
                          blueZCall("RequestPinCode"));
  ASSERT_FALSE(capture.id.isEmpty());

  EXPECT_EQ(agent.respond(capture.id, true, QStringLiteral("1234")), PairingResponse::Answered);
  EXPECT_EQ(agent.respond(capture.id, true, QStringLiteral("1234")),
            PairingResponse::UnknownPrompt);
}

TEST(BluetoothPairingAgentTest, DeclinedPromptIsAnsweredWithoutAnAnswer) {
  BluetoothPairingAgent agent;
  auto* adaptor = agent.findChild<BluetoothAgentAdaptor*>();
  ASSERT_NE(adaptor, nullptr);

  PromptCapture capture;
  QObject::connect(&agent, &BluetoothPairingAgent::promptRequested,
                   [&capture](const PairingPrompt& prompt) { capture.id = prompt.id; });
  QStringList closed;
  QObject::connect(&agent, &BluetoothPairingAgent::promptClosed,
                   [&closed](const QString& id) { closed.append(id); });

  adaptor->RequestPinCode(QDBusObjectPath(QString::fromLatin1(kDevicePath)),
                          blueZCall("RequestPinCode"));
  ASSERT_FALSE(capture.id.isEmpty());

  // Declining is always valid, even with no answer text.
  EXPECT_EQ(agent.respond(capture.id, false, QString()), PairingResponse::Answered);
  EXPECT_EQ(closed, QStringList{capture.id});
}

TEST(BluetoothPairingAgentTest, PasskeyPromptRejectsSevenDigits) {
  BluetoothPairingAgent agent;
  auto* adaptor = agent.findChild<BluetoothAgentAdaptor*>();
  ASSERT_NE(adaptor, nullptr);

  PromptCapture capture;
  QObject::connect(&agent, &BluetoothPairingAgent::promptRequested,
                   [&capture](const PairingPrompt& prompt) {
                     capture.id = prompt.id;
                     capture.kind = prompt.kind;
                   });

  adaptor->RequestPasskey(QDBusObjectPath(QString::fromLatin1(kDevicePath)),
                          blueZCall("RequestPasskey"));
  ASSERT_EQ(capture.kind, PairingPromptKind::Passkey);

  EXPECT_EQ(agent.respond(capture.id, true, QStringLiteral("1234567")),
            PairingResponse::InvalidAnswer);
  EXPECT_EQ(agent.respond(capture.id, true, QStringLiteral("123456\n")),
            PairingResponse::InvalidAnswer);
  EXPECT_EQ(agent.respond(capture.id, true, QStringLiteral("123456")), PairingResponse::Answered);
}

TEST(BluetoothPairingAgentTest, ConfirmationShowsThePasskeyWithLeadingZeros) {
  BluetoothPairingAgent agent;
  auto* adaptor = agent.findChild<BluetoothAgentAdaptor*>();
  ASSERT_NE(adaptor, nullptr);

  PromptCapture capture;
  QObject::connect(&agent, &BluetoothPairingAgent::promptRequested,
                   [&capture](const PairingPrompt& prompt) {
                     capture.id = prompt.id;
                     capture.kind = prompt.kind;
                     capture.passkey = prompt.passkey;
                   });

  adaptor->RequestConfirmation(QDBusObjectPath(QString::fromLatin1(kDevicePath)), 12345u,
                               blueZCall("RequestConfirmation"));

  EXPECT_EQ(capture.kind, PairingPromptKind::Confirm);
  // The speaker shows six digits, so a passkey below 100000 keeps its leading zero.
  EXPECT_EQ(capture.passkey, QStringLiteral("012345"));
  // Confirmation takes no answer text, only yes or no.
  EXPECT_EQ(agent.respond(capture.id, true, QString()), PairingResponse::Answered);
}

TEST(BluetoothPairingAgentTest, UnknownPromptIdIsReported) {
  BluetoothPairingAgent agent;
  EXPECT_EQ(agent.respond(QStringLiteral("pairing-999"), true, QStringLiteral("0000")),
            PairingResponse::UnknownPrompt);
}
