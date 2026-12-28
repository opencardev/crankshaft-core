#include <gtest/gtest.h>

#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include <unistd.h>

#include "../hal/multimedia/AudioHAL.h"
#include "../hal/multimedia/MediaPipeline.h"
#include "../services/audio/AudioRouter.h"

namespace {

class ScopedEnvironmentVariable {
 public:
  ScopedEnvironmentVariable(const char* name, const QByteArray& value)
      : m_name(name), m_hadPreviousValue(qEnvironmentVariableIsSet(name)),
        m_previousValue(qgetenv(name)) {
    qputenv(m_name, value);
  }

  ~ScopedEnvironmentVariable() {
    if (m_hadPreviousValue) {
      qputenv(m_name, m_previousValue);
    } else {
      qunsetenv(m_name);
    }
  }

 private:
  const char* m_name;
  bool m_hadPreviousValue;
  QByteArray m_previousValue;
};

QString runtimeSocketPath(const char* socketName) {
  return QStringLiteral("/run/user/%1/%2").arg(static_cast<uint>(geteuid())).arg(socketName);
}

}  // namespace

TEST(AudioRouterTest, OnlyMediaAndSystemAudioAreDucked) {
  EXPECT_TRUE(audioStreamDuckable(AAudioStreamRole::MEDIA));
  EXPECT_TRUE(audioStreamDuckable(AAudioStreamRole::SYSTEM_AUDIO));
  // Guidance is what ducking yields to, and a phone call must stay audible during guidance.
  EXPECT_FALSE(audioStreamDuckable(AAudioStreamRole::GUIDANCE));
  EXPECT_FALSE(audioStreamDuckable(AAudioStreamRole::PHONE_CALL));
}

TEST(AudioRouterTest, InitializeReturnsTrueWhenPipeWireSocketExists) {
  QTemporaryDir runtimeDir;
  ASSERT_TRUE(runtimeDir.isValid());

  QFile socketFile(runtimeDir.filePath(QStringLiteral("pipewire-0")));
  ASSERT_TRUE(socketFile.open(QIODevice::WriteOnly));
  socketFile.close();

  ScopedEnvironmentVariable pipewireRuntimeDir("PIPEWIRE_RUNTIME_DIR", runtimeDir.path().toUtf8());
  ScopedEnvironmentVariable xdgRuntimeDir("XDG_RUNTIME_DIR", runtimeDir.path().toUtf8());
  ScopedEnvironmentVariable pulseServer("PULSE_SERVER", QByteArray());

  MediaPipeline mediaPipeline;
  AudioRouter audioRouter(&mediaPipeline);

  EXPECT_TRUE(audioRouter.initialize());
  EXPECT_TRUE(audioRouter.shutdown());
}

TEST(AudioRouterTest, InitializeReturnsFalseAfterBackendDisappearsAndShutdown) {
  const QString pipewireSocket = runtimeSocketPath("pipewire-0");
  const QString pulseSocket = runtimeSocketPath("pulse/native");
  if (QFileInfo::exists(pipewireSocket) || QFileInfo::exists(pulseSocket)) {
    GTEST_SKIP() << "System audio sockets are present; skip the no-backend regression path";
  }

  QTemporaryDir runtimeDir;
  ASSERT_TRUE(runtimeDir.isValid());

  QFile socketFile(runtimeDir.filePath(QStringLiteral("pipewire-0")));
  ASSERT_TRUE(socketFile.open(QIODevice::WriteOnly));
  socketFile.close();

  ScopedEnvironmentVariable pipewireRuntimeDir("PIPEWIRE_RUNTIME_DIR", runtimeDir.path().toUtf8());
  ScopedEnvironmentVariable xdgRuntimeDir("XDG_RUNTIME_DIR", runtimeDir.path().toUtf8());
  ScopedEnvironmentVariable pulseServer("PULSE_SERVER", QByteArray());

  MediaPipeline mediaPipeline;
  AudioRouter audioRouter(&mediaPipeline);

  ASSERT_TRUE(audioRouter.initialize());
  EXPECT_TRUE(audioRouter.shutdown());

  ASSERT_TRUE(QFile::remove(socketFile.fileName()));
  EXPECT_FALSE(audioRouter.initialize());
  EXPECT_TRUE(audioRouter.shutdown());
}

namespace {

const QString kHdmi = QStringLiteral("alsa_output.hdmi");
const QString kSpeaker = QStringLiteral("bluez_output.AA_BB_CC_DD_EE_FF.1");

QList<AudioOutput> listing(bool withSpeaker) {
  QList<AudioOutput> outputs = {AudioOutput{kHdmi, QStringLiteral("HDMI"), false}};
  if (withSpeaker) {
    outputs.append(AudioOutput{kSpeaker, QStringLiteral("Car Speaker"), true});
  }
  return outputs;
}

}  // namespace

TEST(AudioRouterTest, BluetoothSpeakerDoesNotReplaceTheSavedOutput) {
  MediaPipeline mediaPipeline;
  AudioRouter audioRouter(&mediaPipeline);

  audioRouter.applyOutputListing(listing(false));
  // Whether the sink opens depends on the sound server, so only the saved choice is checked.
  audioRouter.setOutputDevice(kHdmi);
  ASSERT_EQ(audioRouter.outputDevice(), kHdmi);

  // The speaker connects and is selected for this session, but the user's choice is kept.
  audioRouter.applyOutputListing(listing(true));
  EXPECT_EQ(audioRouter.outputDevice(), kHdmi);
  EXPECT_EQ(audioRouter.stateSnapshot()[QStringLiteral("outputs")].toList().size(), 2);

  // The speaker disconnects. The saved choice is still the one in effect.
  audioRouter.applyOutputListing(listing(false));
  EXPECT_EQ(audioRouter.outputDevice(), kHdmi);
}

TEST(AudioRouterTest, StartupListingDoesNotSelectAConnectedSpeaker) {
  MediaPipeline mediaPipeline;
  AudioRouter audioRouter(&mediaPipeline);

  // The speaker is already connected when the router first reads the listing.
  audioRouter.applyOutputListing(listing(true));
  EXPECT_TRUE(audioRouter.outputDevice().isEmpty());
}

TEST(AudioRouterTest, OutputOutsideTheListingIsRejectedAndNotRemembered) {
  MediaPipeline mediaPipeline;
  AudioRouter audioRouter(&mediaPipeline);

  audioRouter.applyOutputListing(listing(false));
  EXPECT_FALSE(audioRouter.setOutputDevice(QStringLiteral("alsa_output.missing")));
  EXPECT_TRUE(audioRouter.outputDevice().isEmpty());
}

TEST(AudioRouterTest, BluetoothAutoSelectIsOnByDefaultAndCanBeTurnedOff) {
  MediaPipeline mediaPipeline;
  AudioRouter audioRouter(&mediaPipeline);

  EXPECT_TRUE(audioRouter.bluetoothAutoSelect());
  EXPECT_TRUE(audioRouter.setBluetoothAutoSelect(false));
  EXPECT_FALSE(audioRouter.bluetoothAutoSelect());
  EXPECT_FALSE(audioRouter.stateSnapshot()[QStringLiteral("bluetooth_auto_select")].toBool());
}

TEST(AudioRouterTest, ChangingTheOutputBeforePlaybackSettlesKeepsItPlaying) {
  AudioHAL audio;
  ASSERT_TRUE(audio.startStream(QString(), 48000, 2));
  ASSERT_TRUE(audio.isPlaybackRequested());

  // A speaker that reconnects changes the output twice, before any sound has played. The names
  // do not exist, so each change ends on the default output, which must also keep playing.
  audio.setOutputDevice(QStringLiteral("missing-speaker"));
  EXPECT_TRUE(audio.isPlaybackRequested());
  audio.setOutputDevice(QStringLiteral("another-missing-speaker"));
  EXPECT_TRUE(audio.isPlaybackRequested());
}

TEST(AudioRouterTest, OutOfRangeLevelsAreRejected) {
  MediaPipeline mediaPipeline;
  AudioRouter audioRouter(&mediaPipeline);

  EXPECT_FALSE(audioRouter.setVolume(101));
  EXPECT_FALSE(audioRouter.setVolume(-1));
  EXPECT_FALSE(audioRouter.setBalance(-101));
  EXPECT_FALSE(audioRouter.setBalance(101));
}