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

#include "AudioHAL.h"

#include <QScopeGuard>

#include <gst/app/gstappsrc.h>
#include <gst/gst.h>

#include <QDebug>
#include <QHash>

namespace {

// Every source is converted to this rate before it reaches the mixer.
constexpr int kMixRate = 48000;

// A live source with no data is waited on for at most this long, so one idle
// channel (for example guidance between prompts) does not stall the others.
// 100 ms (was 40), as the phone sends 43 ms blocks up to 70 ms apart.
constexpr guint64 kMixerLatencyNs = 100ULL * 1000 * 1000;

// Bluetooth headphones add about 190 ms of delay. The output must hold more
// than that (the default is 200 ms, half of which is usable), or all audio arrives too late
// and the sound server discards it without an error.
constexpr gint64 kSinkBufferTimeUs = 400LL * 1000;

// Applies to every output, including the one autoaudiosink picks by itself.
void configureOutput(GstBin*, GstBin*, GstElement* element, gpointer) {
  if (g_object_class_find_property(G_OBJECT_GET_CLASS(element), "buffer-time")) {
    g_object_set(G_OBJECT(element), "buffer-time", kSinkBufferTimeUs, nullptr);
  }
}

}  // namespace

class AudioHAL::AudioHALPrivate {
 public:
  GstElement* pipeline = nullptr;
  GstElement* mixer = nullptr;
  GstElement* volume = nullptr;  // master volume and mute, after the mixer
  GstElement* sink = nullptr;
  GstBus* bus = nullptr;
  guint busWatchId = 0;

  // Source name to the appsrc that feeds it.
  QHash<QString, GstElement*> sources;

  QString outputDevice;  // empty = system default sink
  bool sinkDegraded = false;  // true when only a null sink could be put in place
  int currentVolume = 50;
  bool isMuted = false;

  static gboolean busCallback(GstBus* bus, GstMessage* message, gpointer userData);
};

gboolean AudioHAL::AudioHALPrivate::busCallback(GstBus* bus, GstMessage* message,
                                                gpointer userData) {
  AudioHAL* self = static_cast<AudioHAL*>(userData);

  switch (GST_MESSAGE_TYPE(message)) {
    case GST_MESSAGE_ERROR: {
      GError* err;
      gchar* debugInfo;
      gst_message_parse_error(message, &err, &debugInfo);
      qWarning() << "GStreamer error from" << GST_OBJECT_NAME(message->src) << ":" << err->message;
      qWarning() << "Debug info:" << (debugInfo ? debugInfo : "none");

      emit self->errorOccurred(QString("Audio pipeline error: %1").arg(err->message));

      g_clear_error(&err);
      g_free(debugInfo);
      break;
    }
    case GST_MESSAGE_EOS:
      qDebug() << "Audio stream reached end-of-stream";
      break;
    case GST_MESSAGE_STATE_CHANGED:
      if (GST_MESSAGE_SRC(message) == GST_OBJECT(self->d->pipeline)) {
        GstState oldState, newState, pending;
        gst_message_parse_state_changed(message, &oldState, &newState, &pending);
        qDebug() << "Audio pipeline state changed from" << gst_element_state_get_name(oldState)
                 << "to" << gst_element_state_get_name(newState);
      }
      break;
    default:
      break;
  }

  return TRUE;
}

AudioHAL::AudioHAL(QObject* parent) : QObject(parent), d(new AudioHALPrivate()) {
  // Initialize GStreamer
  if (!gst_is_initialized()) {
    gst_init(nullptr, nullptr);
  }

  initializePipeline();
}

AudioHAL::~AudioHAL() {
  cleanup();
  delete d;
}

bool AudioHAL::initializePipeline() {
  // Graph: [sources] -> audiomixer -> volume (master) -> sink
  d->pipeline = gst_pipeline_new("audio-pipeline");
  d->mixer = gst_element_factory_make("audiomixer", "audio-mixer");
  d->volume = gst_element_factory_make("volume", "volume-control");
  d->sink = gst_element_factory_make("autoaudiosink", "audio-sink");

  if (!d->pipeline || !d->mixer || !d->volume || !d->sink) {
    qCritical() << "Failed to create GStreamer audio elements";
    cleanup();
    return false;
  }

  g_signal_connect(d->pipeline, "deep-element-added", G_CALLBACK(configureOutput), nullptr);
  gst_bin_add_many(GST_BIN(d->pipeline), d->mixer, d->volume, d->sink, nullptr);

  if (!gst_element_link_many(d->mixer, d->volume, d->sink, nullptr)) {
    qCritical() << "Failed to link GStreamer audio elements";
    cleanup();
    return false;
  }

  g_object_set(G_OBJECT(d->mixer), "latency", kMixerLatencyNs, nullptr);

  // Set up bus monitoring
  d->bus = gst_pipeline_get_bus(GST_PIPELINE(d->pipeline));
  d->busWatchId = gst_bus_add_watch(d->bus, AudioHALPrivate::busCallback, this);
  gst_object_unref(d->bus);

  // Set initial volume and mute on the master stage
  setVolume(d->currentVolume);

  qDebug() << "Audio pipeline initialized successfully";
  return true;
}

void AudioHAL::cleanup() {
  if (d->busWatchId) {
    g_source_remove(d->busWatchId);
    d->busWatchId = 0;
  }

  if (d->pipeline) {
    gst_element_set_state(d->pipeline, GST_STATE_NULL);
    gst_object_unref(d->pipeline);
    d->pipeline = nullptr;
    d->mixer = nullptr;
    d->volume = nullptr;
    d->sink = nullptr;
    d->sources.clear();
  }
}

bool AudioHAL::addSource(const QString& name, int sampleRate) {
  if (!d->pipeline || !d->mixer) {
    qWarning() << "Audio pipeline not initialized; cannot add source" << name;
    return false;
  }

  if (d->sources.contains(name)) {
    return true;
  }

  GstElement* appsrc = gst_element_factory_make("appsrc", nullptr);
  GstElement* convert = gst_element_factory_make("audioconvert", nullptr);
  GstElement* resample = gst_element_factory_make("audioresample", nullptr);
  GstElement* filter = gst_element_factory_make("capsfilter", nullptr);
  if (!appsrc || !convert || !resample || !filter) {
    qCritical() << "Failed to create elements for audio source" << name;
    for (GstElement* element : {appsrc, convert, resample, filter}) {
      if (element) {
        gst_object_unref(element);
      }
    }
    return false;
  }

  // The core starts the pipeline before adding sources, and sources added while
  // it is starting stay silent until it restarts. Stop it here, and restart it on return.
  const GstState previous = GST_STATE_TARGET(d->pipeline);
  gst_element_set_state(d->pipeline, GST_STATE_NULL);
  const auto restart =
      qScopeGuard([this, previous] { gst_element_set_state(d->pipeline, previous); });

  // Input is stereo S16LE at the source's own rate. Pushes are live and carry
  // no timestamps, so the appsrc stamps them on the pipeline clock.
  GstCaps* inputCaps =
      gst_caps_new_simple("audio/x-raw", "format", G_TYPE_STRING, "S16LE", "layout",
                          G_TYPE_STRING, "interleaved", "rate", G_TYPE_INT, sampleRate, "channels",
                          G_TYPE_INT, 2, nullptr);
  GstCaps* mixCaps =
      gst_caps_new_simple("audio/x-raw", "format", G_TYPE_STRING, "S16LE", "layout",
                          G_TYPE_STRING, "interleaved", "rate", G_TYPE_INT, kMixRate, "channels",
                          G_TYPE_INT, 2, nullptr);

  g_object_set(G_OBJECT(appsrc), "caps", inputCaps, "format", GST_FORMAT_TIME, "is-live", TRUE,
               "do-timestamp", TRUE,
               // Without these the source reports a maximum latency of zero, the
               // pipeline cannot agree on a latency, and audio is dropped as late.
               "min-latency", G_GINT64_CONSTANT(0), "max-latency", G_GINT64_CONSTANT(-1), nullptr);
  g_object_set(G_OBJECT(filter), "caps", mixCaps, nullptr);
  gst_caps_unref(inputCaps);
  gst_caps_unref(mixCaps);

  // The bin owns the elements once they are added. On failure they are removed
  // again, so nothing is left in the pipeline that is not a source.
  gst_bin_add_many(GST_BIN(d->pipeline), appsrc, convert, resample, filter, nullptr);
  if (!gst_element_link_many(appsrc, convert, resample, filter, nullptr)) {
    qCritical() << "Failed to link audio source" << name;
    gst_bin_remove_many(GST_BIN(d->pipeline), appsrc, convert, resample, filter, nullptr);
    return false;
  }

  GstPad* mixerPad = gst_element_request_pad_simple(d->mixer, "sink_%u");
  GstPad* filterSrcPad = gst_element_get_static_pad(filter, "src");
  const bool linked = mixerPad && filterSrcPad &&
                      gst_pad_link(filterSrcPad, mixerPad) == GST_PAD_LINK_OK;
  if (filterSrcPad) {
    gst_object_unref(filterSrcPad);
  }
  if (!linked) {
    qCritical() << "Failed to connect audio source to mixer:" << name;
    if (mixerPad) {
      gst_element_release_request_pad(d->mixer, mixerPad);
      gst_object_unref(mixerPad);
    }
    gst_bin_remove_many(GST_BIN(d->pipeline), appsrc, convert, resample, filter, nullptr);
    return false;
  }
  gst_object_unref(mixerPad);

  d->sources.insert(name, appsrc);
  qDebug() << "Audio source added:" << name << sampleRate << "Hz";
  return true;
}

bool AudioHAL::setVolume(int volume) {
  if (volume < 0 || volume > 100) {
    qWarning() << "Invalid volume level:" << volume;
    return false;
  }

  d->currentVolume = volume;

  if (d->volume) {
    double gstVolume = volume / 100.0;
    g_object_set(G_OBJECT(d->volume), "volume", gstVolume, nullptr);
    qDebug() << "Audio volume set to" << volume << "%";
    // Qt's emit macro is not visible to cppcheck, which reads the next line as a declaration.
    // cppcheck-suppress shadowFunction
    emit volumeChanged(volume);
    return true;
  }

  return false;
}

int AudioHAL::getVolume() const {
  return d->currentVolume;
}

bool AudioHAL::setMute(bool muted) {
  d->isMuted = muted;

  if (d->volume) {
    g_object_set(G_OBJECT(d->volume), "mute", muted, nullptr);
    qDebug() << "Audio mute set to" << muted;
    // Qt's emit macro is not visible to cppcheck, which reads the next line as a declaration.
    // cppcheck-suppress shadowFunction
    emit muteChanged(muted);
    return true;
  }

  return false;
}

bool AudioHAL::isMuted() const {
  return d->isMuted;
}

bool AudioHAL::setOutputDevice(const QString& sinkName) {
  if (!d->pipeline || !d->volume) {
    qWarning() << "Audio pipeline not initialized; cannot select output" << sinkName;
    return false;
  }

  if (sinkName == d->outputDevice && !d->sinkDegraded) {
    return true;
  }

  // Swap the sink with the pipeline stopped, then restart it in its previous state.
  // Going to READY only connects to the sound server. The stream for the device is
  // created later, when playback starts, so a missing device is caught by the
  // router's listing check, not here.
  auto replaceSink = [this](const char* factoryName, const QString& device) -> bool {
    // Timeout 0 reads the current state without waiting on a transition in progress.
    GstState previous = GST_STATE_NULL;
    gst_element_get_state(d->pipeline, &previous, nullptr, 0);
    gst_element_set_state(d->pipeline, GST_STATE_NULL);

    if (d->sink) {
      gst_bin_remove(GST_BIN(d->pipeline), d->sink);  // drops the old sink
      d->sink = nullptr;
    }

    bool ok = false;
    GstElement* sink = gst_element_factory_make(factoryName, "audio-sink");
    if (!sink) {
      qCritical() << "Failed to create audio sink" << factoryName;
    } else {
      if (!device.isEmpty()) {
        g_object_set(G_OBJECT(sink), "device", device.toUtf8().constData(), nullptr);
      }
      if (qstrcmp(factoryName, "fakesink") == 0) {
        // Discarding audio in real time keeps the pipeline clock running like a real sink.
        g_object_set(G_OBJECT(sink), "sync", TRUE, nullptr);
      }
      gst_bin_add(GST_BIN(d->pipeline), sink);

      const bool linked = gst_element_link(d->volume, sink);
      if (linked && gst_element_set_state(sink, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE) {
        d->sink = sink;
        ok = true;
      } else {
        qCritical() << "Audio sink" << factoryName << "cannot be used for" << device;
        if (linked) {
          gst_element_unlink(d->volume, sink);
        }
        gst_bin_remove(GST_BIN(d->pipeline), sink);
      }
    }

    gst_element_set_state(d->pipeline, previous);
    return ok;
  };

  if (!sinkName.isEmpty() && replaceSink("pulsesink", sinkName)) {
    d->outputDevice = sinkName;
    d->sinkDegraded = false;
    qDebug() << "Audio output set to" << sinkName;
    return true;
  }

  if (!sinkName.isEmpty()) {
    qWarning() << "Audio output" << sinkName << "unavailable; using the system default";
  }

  const bool restored = replaceSink("autoaudiosink", QString());
  if (!restored) {
    // Never leave the pipeline without a sink: a null sink keeps the sources flowing.
    qCritical() << "Failed to restore the default audio output; audio is discarded until a "
                   "later output change succeeds";
    replaceSink("fakesink", QString());
  }
  d->sinkDegraded = !restored;
  d->outputDevice.clear();
  return sinkName.isEmpty() && restored;
}

QString AudioHAL::outputDevice() const {
  return d->outputDevice;
}

bool AudioHAL::isSinkDegraded() const {
  return d->sinkDegraded;
}

bool AudioHAL::startStream(const QString& streamName, int sampleRate, int channels) {
  if (!d->pipeline) {
    qWarning() << "Audio pipeline not initialized";
    return false;
  }

  // Sources carry their own format (see addSource), so starting only needs the
  // pipeline to reach PLAYING.
  // Start pipeline
  GstStateChangeReturn ret = gst_element_set_state(d->pipeline, GST_STATE_PLAYING);
  if (ret == GST_STATE_CHANGE_FAILURE) {
    qCritical() << "Failed to start audio stream";
    return false;
  }

  qDebug() << "Audio stream started:" << streamName << "(" << sampleRate << "Hz," << channels
           << "channels)";
  // Qt's emit macro is not visible to cppcheck, which reads the next line as a declaration.
  // cppcheck-suppress shadowFunction
  emit streamStarted(streamName);
  return true;
}

bool AudioHAL::stopStream(const QString& streamName) {
  if (!d->pipeline) {
    return false;
  }

  GstStateChangeReturn ret = gst_element_set_state(d->pipeline, GST_STATE_NULL);
  if (ret == GST_STATE_CHANGE_FAILURE) {
    qCritical() << "Failed to stop audio stream";
    return false;
  }

  qDebug() << "Audio stream stopped:" << streamName;
  // Qt's emit macro is not visible to cppcheck, which reads the next line as a declaration.
  // cppcheck-suppress shadowFunction
  emit streamStopped(streamName);
  return true;
}

bool AudioHAL::pushAudioData(const QString& source, const QByteArray& data) {
  GstElement* appsrc = d->sources.value(source, nullptr);
  if (!appsrc) {
    qWarning() << "Unknown audio source:" << source;
    return false;
  }

  // Create GStreamer buffer
  GstBuffer* buffer = gst_buffer_new_allocate(nullptr, data.size(), nullptr);
  GstMapInfo map;
  gst_buffer_map(buffer, &map, GST_MAP_WRITE);
  memcpy(map.data, data.constData(), data.size());
  gst_buffer_unmap(buffer, &map);

  // Push buffer to this source's appsrc
  GstFlowReturn ret = gst_app_src_push_buffer(GST_APP_SRC(appsrc), buffer);

  if (ret != GST_FLOW_OK) {
    qWarning() << "Failed to push audio data, flow return:" << ret;
    return false;
  }

  return true;
}

