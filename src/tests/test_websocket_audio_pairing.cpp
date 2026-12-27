#include <gtest/gtest.h>

#include "../services/websocket/WebSocketServer.h"

namespace {

using Server = WebSocketServer;

QString parseReason(const QString& topic, const QVariantMap& payload) {
  Server::AudioCommand command;
  QString reason;
  EXPECT_FALSE(Server::parseAudioCommand(topic, payload, command, reason));
  return reason;
}

}  // namespace

TEST(WebSocketAudioCommandTest, VolumeAndBalanceMustBeIntegers) {
  Server::AudioCommand command;
  QString reason;

  ASSERT_TRUE(Server::parseAudioCommand(QStringLiteral("audio/volume/set"),
                                        QVariantMap{{QStringLiteral("volume"), 40}}, command,
                                        reason));
  EXPECT_EQ(command.intValue, 40);

  ASSERT_TRUE(Server::parseAudioCommand(QStringLiteral("audio/balance/set"),
                                        QVariantMap{{QStringLiteral("balance"), -75}}, command,
                                        reason));
  EXPECT_EQ(command.intValue, -75);

  EXPECT_EQ(parseReason(QStringLiteral("audio/volume/set"),
                        QVariantMap{{QStringLiteral("volume"), QStringLiteral("loud")}}),
            QStringLiteral("invalid_payload"));
  EXPECT_EQ(parseReason(QStringLiteral("audio/volume/set"), QVariantMap{}),
            QStringLiteral("invalid_payload"));
  EXPECT_EQ(parseReason(QStringLiteral("audio/balance/set"),
                        QVariantMap{{QStringLiteral("balance"), QStringLiteral("left")}}),
            QStringLiteral("invalid_payload"));
}

TEST(WebSocketAudioCommandTest, MuteDuckingAndAutoSelectMustBeBooleans) {
  Server::AudioCommand command;
  QString reason;

  ASSERT_TRUE(Server::parseAudioCommand(QStringLiteral("audio/mute/set"),
                                        QVariantMap{{QStringLiteral("muted"), true}}, command,
                                        reason));
  EXPECT_TRUE(command.boolValue);

  ASSERT_TRUE(Server::parseAudioCommand(QStringLiteral("audio/ducking/set"),
                                        QVariantMap{{QStringLiteral("enabled"), false}}, command,
                                        reason));
  EXPECT_FALSE(command.boolValue);

  ASSERT_TRUE(Server::parseAudioCommand(QStringLiteral("audio/bluetooth_auto_select/set"),
                                        QVariantMap{{QStringLiteral("enabled"), true}}, command,
                                        reason));
  EXPECT_TRUE(command.boolValue);

  // A string or number is not a boolean, even when it looks like one.
  EXPECT_EQ(parseReason(QStringLiteral("audio/mute/set"),
                        QVariantMap{{QStringLiteral("muted"), QStringLiteral("true")}}),
            QStringLiteral("invalid_payload"));
  EXPECT_EQ(parseReason(QStringLiteral("audio/mute/set"),
                        QVariantMap{{QStringLiteral("muted"), 1}}),
            QStringLiteral("invalid_payload"));
  EXPECT_EQ(parseReason(QStringLiteral("audio/ducking/set"),
                        QVariantMap{{QStringLiteral("enabled"), QStringLiteral("yes")}}),
            QStringLiteral("invalid_payload"));
  EXPECT_EQ(parseReason(QStringLiteral("audio/bluetooth_auto_select/set"), QVariantMap{}),
            QStringLiteral("invalid_payload"));
}

TEST(WebSocketAudioCommandTest, OutputAcceptsEmptyDefaultAndSinkNames) {
  Server::AudioCommand command;
  QString reason;

  ASSERT_TRUE(Server::parseAudioCommand(QStringLiteral("audio/output/set"),
                                        QVariantMap{{QStringLiteral("device"), QString()}}, command,
                                        reason));
  EXPECT_TRUE(command.device.isEmpty());

  ASSERT_TRUE(Server::parseAudioCommand(
      QStringLiteral("audio/output/set"),
      QVariantMap{{QStringLiteral("device"), QStringLiteral("bluez_output.AA_BB_CC_DD_EE_FF.1")}},
      command, reason));
  EXPECT_EQ(command.device, QStringLiteral("bluez_output.AA_BB_CC_DD_EE_FF.1"));

  EXPECT_EQ(parseReason(QStringLiteral("audio/output/set"), QVariantMap{}),
            QStringLiteral("invalid_payload"));
  EXPECT_EQ(parseReason(QStringLiteral("audio/output/set"),
                        QVariantMap{{QStringLiteral("device"), 3}}),
            QStringLiteral("invalid_payload"));
}

TEST(WebSocketAudioCommandTest, UnknownAudioTopicIsRejectedWithItsOwnReason) {
  EXPECT_EQ(parseReason(QStringLiteral("audio/unknown/set"),
                        QVariantMap{{QStringLiteral("volume"), 10}}),
            QStringLiteral("unknown_audio_topic"));
}

TEST(WebSocketPairingResponseTest, ParsesIdAcceptAndAnswer) {
  Server::PairingResponseRequest request;
  ASSERT_TRUE(Server::parsePairingResponse(
      QVariantMap{{QStringLiteral("id"), QStringLiteral("pairing-1")},
                  {QStringLiteral("accept"), true},
                  {QStringLiteral("answer"), QStringLiteral("0000")}},
      request));
  EXPECT_EQ(request.id, QStringLiteral("pairing-1"));
  EXPECT_TRUE(request.accepted);
  EXPECT_EQ(request.answer, QStringLiteral("0000"));
}

TEST(WebSocketPairingResponseTest, AnswerIsOptional) {
  Server::PairingResponseRequest request;
  ASSERT_TRUE(Server::parsePairingResponse(
      QVariantMap{{QStringLiteral("id"), QStringLiteral("pairing-2")},
                  {QStringLiteral("accept"), false}},
      request));
  EXPECT_FALSE(request.accepted);
  EXPECT_TRUE(request.answer.isEmpty());
}

TEST(WebSocketPairingResponseTest, RejectsMissingOrNonStringId) {
  Server::PairingResponseRequest request;
  EXPECT_FALSE(Server::parsePairingResponse(QVariantMap{{QStringLiteral("accept"), true}},
                                            request));
  EXPECT_FALSE(Server::parsePairingResponse(
      QVariantMap{{QStringLiteral("id"), QString()}, {QStringLiteral("accept"), true}}, request));
  EXPECT_FALSE(Server::parsePairingResponse(
      QVariantMap{{QStringLiteral("id"), 5}, {QStringLiteral("accept"), true}}, request));
}

TEST(WebSocketPairingResponseTest, RejectsNonBooleanAccept) {
  Server::PairingResponseRequest request;
  EXPECT_FALSE(Server::parsePairingResponse(
      QVariantMap{{QStringLiteral("id"), QStringLiteral("pairing-3")},
                  {QStringLiteral("accept"), QStringLiteral("true")}},
      request));
  EXPECT_FALSE(Server::parsePairingResponse(
      QVariantMap{{QStringLiteral("id"), QStringLiteral("pairing-3")}}, request));
}

TEST(WebSocketPairingResponseTest, ReasonMatchesTheAgentOutcome) {
  EXPECT_TRUE(Server::pairingResponseReason(PairingResponse::Answered).isEmpty());
  EXPECT_EQ(Server::pairingResponseReason(PairingResponse::UnknownPrompt),
            QStringLiteral("unknown_prompt"));
  EXPECT_EQ(Server::pairingResponseReason(PairingResponse::InvalidAnswer),
            QStringLiteral("invalid_answer"));
}
