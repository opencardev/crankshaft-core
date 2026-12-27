#include <gtest/gtest.h>

#include "hal/wireless/BluetoothPairingAgent.h"

// Only the unknown-prompt path is tested here. Everything else in the agent replies to a
// real D-Bus call (createReply / createErrorReply), and that needs a system bus: a test
// message that did not come from D-Bus asserts inside Qt. Answer validation is tested in
// test_bluetooth_pairing_prompts.cpp, and the prompt queue in its own tests.

TEST(BluetoothPairingAgentTest, UnknownPromptIdIsReported) {
  BluetoothPairingAgent agent;
  EXPECT_EQ(agent.respond(QStringLiteral("pairing-999"), true, QStringLiteral("0000")),
            PairingResponse::UnknownPrompt);
  EXPECT_EQ(agent.respond(QStringLiteral("pairing-999"), false, QString()),
            PairingResponse::UnknownPrompt);
}
