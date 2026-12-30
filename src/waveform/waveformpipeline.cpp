/*
 * Strawberry Music Player
 * Copyright 2026, Strawberry contributors
 * Copyright 2026, Jonas Kvinge <jonas@jkvinge.net>
 *
 * Strawberry is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Strawberry is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Strawberry.  If not, see <http://www.gnu.org/licenses/>.
 *
 */

#include "waveformpipeline.h"

#include <cstring>

#include <memory>

#include <glib.h>
#include <glib-object.h>
#include <gst/gst.h>
#include <gst/app/gstappsink.h>

#include <QObject>
#include <QCoreApplication>
#include <QThread>
#include <QTimer>
#include <QString>
#include <QUrl>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/signalchecker.h"
#include "engine/gstpadutils.h"
#include "engine/gstiopriority.h"
#include "engine/gstthreadtaskpool.h"
#include "utilities/urlutils.h"
#include "utilities/threadutils.h"
#include "waveform/waveformbuilder.h"

using std::make_unique;
using std::make_shared;

namespace {
constexpr int kSeekIntervalMsec = 2000;
constexpr int kMaxRestarts = 3;
}  // namespace

WaveformPipeline::WaveformPipeline(const QUrl &url, QObject *parent)
    : QObject(parent),
      url_(url),
      pipeline_(nullptr),
      convert_element_(nullptr),
      success_(false),
      running_(false),
      error_received_(false),
      finished_(false),
      has_audio_(false),
      restarts_(0),
      seek_timer_(new QTimer(this)) {

  seek_timer_->setInterval(kSeekIntervalMsec);
  QObject::connect(seek_timer_, &QTimer::timeout, this, &WaveformPipeline::SeekToStart);

}

// Calls the callback once in the thread of the context object when the pipeline finished, also when it finished already.
// Connecting to Finished directly misses the signal when the pipeline finished before connecting.
void WaveformPipeline::NotifyFinished(QObject *context, const std::function<void()> &callback) {

  // The callback is only called once, it can be called both by the signal and below when the pipeline finished while connecting.
  SharedPtr<bool> called = make_shared<bool>(false);
  SharedPtr<QMetaObject::Connection> connection = make_shared<QMetaObject::Connection>();
  const auto call_once = [called, connection, callback]() {
    if (*called) return;
    *called = true;
    QObject::disconnect(*connection);
    callback();
  };

  *connection = QObject::connect(this, &WaveformPipeline::Finished, context, call_once);

  // The finished flag is set before the signal is emitted, so when it is not set here, the signal is emitted after connecting.
  if (finished_.load()) {
    QMetaObject::invokeMethod(context, call_once, Qt::QueuedConnection);
  }

}

WaveformPipeline::~WaveformPipeline() {

  Cleanup();

}

GstElement *WaveformPipeline::CreateElement(const QByteArray &factory_name) {

  GstElement *element = gst_element_factory_make(factory_name.constData(), nullptr);

  if (element) {
    gst_bin_add(GST_BIN(pipeline_), element);
  }
  else {
    qLog(Warning) << "Unable to create gstreamer element" << factory_name;
  }

  return element;

}

void WaveformPipeline::Start() {

  Q_ASSERT(QThread::currentThread() == thread());
  Q_ASSERT(QThread::currentThread() != qApp->thread());

  Utilities::SetThreadIOPriority(Utilities::IoPriority::IOPRIO_CLASS_IDLE);

  if (pipeline_) {
    return;
  }

  pipeline_ = gst_pipeline_new("waveform-pipeline");

  GstElement *decodebin = CreateElement("uridecodebin");
  GstElement *convert_element = CreateElement("audioconvert");
  GstElement *resample = CreateElement("audioresample");
  GstElement *appsink = CreateElement("appsink");

  if (!decodebin || !convert_element || !resample || !appsink) {
    gst_object_unref(GST_OBJECT(pipeline_));
    pipeline_ = nullptr;
    finished_ = true;
    Q_EMIT Finished(false);
    return;
  }

  // Join the converter and resampler together.
  if (!gst_element_link_many(convert_element, resample, nullptr)) {
    qLog(Error) << "Failed to link audioconvert to audioresample";
    gst_object_unref(GST_OBJECT(pipeline_));
    pipeline_ = nullptr;
    finished_ = true;
    Q_EMIT Finished(false);
    return;
  }

  // Mono S16LE at the native sample rate: the "rate" key is deliberately omitted so transients are preserved (unlike chromaprint's 11 kHz downmix).
  GstCaps *caps = gst_caps_new_simple("audio/x-raw", "format", G_TYPE_STRING, "S16LE", "channels", G_TYPE_INT, 1, nullptr);
  const bool resample_to_sink_linked = gst_element_link_filtered(resample, appsink, caps);
  gst_caps_unref(caps);
  if (!resample_to_sink_linked) {
    qLog(Error) << "Failed to link audioresample to appsink with filter";
    gst_object_unref(GST_OBJECT(pipeline_));
    pipeline_ = nullptr;
    finished_ = true;
    Q_EMIT Finished(false);
    return;
  }

  convert_element_ = convert_element;

  builder_ = make_unique<WaveformBuilder>();

  // appsink: pull-based, no playback-clock throttling.
  GstAppSinkCallbacks callbacks;
  memset(&callbacks, 0, sizeof(callbacks));
  callbacks.new_sample = NewBufferCallback;
  gst_app_sink_set_callbacks(reinterpret_cast<GstAppSink*>(appsink), &callbacks, this, nullptr);
  g_object_set(G_OBJECT(appsink), "sync", FALSE, nullptr);

  // Set properties.
  QByteArray gst_url = Utilities::UrlForGStreamer(url_);
  g_object_set(decodebin, "uri", gst_url.constData(), nullptr);

  // Connect signals.
  CHECKED_GCONNECT(decodebin, "pad-added", &NewPadCallback, this);
  GstBus *bus = gst_pipeline_get_bus(GST_PIPELINE(pipeline_));
  if (bus) {
    gst_bus_set_sync_handler(bus, BusCallbackSync, this, nullptr);
    gst_object_unref(bus);
  }

  // Start playing.
  running_ = true;
  gst_element_set_state(pipeline_, GST_STATE_PLAYING);
  seek_timer_->start();

}

// Loading an AIFF file sometimes stops when the parser starts before decodebin has linked it, usually decodebin hides that error, so the pipeline never finishes.
// When there is no audio after a while, a seek to the start starts the parser again, it's not accepted before the audio is linked, so it's tried until it is.
void WaveformPipeline::SeekToStart() {

  if (!pipeline_ || !running_ || has_audio_ || gst_element_seek_simple(pipeline_, GST_FORMAT_TIME, GST_SEEK_FLAG_FLUSH, 0)) {
    seek_timer_->stop();
  }

}

// Starts the pipeline again when the error was not hidden, or when the file ended without any audio, a seek doesn't always help then.
void WaveformPipeline::Restart() {

  if (!pipeline_) return;

  qLog(Debug) << "No audio was decoded, starting again for" << url_;

  gst_element_set_state(pipeline_, GST_STATE_NULL);
  error_received_ = false;
  running_ = true;
  gst_element_set_state(pipeline_, GST_STATE_PLAYING);
  seek_timer_->start();

}

void WaveformPipeline::ReportError(GstMessage *msg) {

  GError *error = nullptr;
  gchar *debugs = nullptr;

  gst_message_parse_error(msg, &error, &debugs);
  QString message;
  if (error) {
    message = QString::fromUtf8(error->message);
    g_error_free(error);
  }
  g_free(debugs);

  qLog(Error) << "Error processing" << url_ << ":" << message;

}

void WaveformPipeline::NewPadCallback(GstElement *element, GstPad *pad, gpointer self) {

  Q_UNUSED(element)

  WaveformPipeline *instance = reinterpret_cast<WaveformPipeline*>(self);

  if (!instance->running_) {
    qLog(Warning) << "Received gstreamer callback after pipeline has stopped.";
    return;
  }

  // Only link the audio, not pads for video or subtitles, which would otherwise replace the audio pad.
  if (!GstPadIsAudio(pad)) return;

  GstPad *const audiopad = gst_element_get_static_pad(instance->convert_element_, "sink");
  if (!audiopad) return;

  if (GST_PAD_IS_LINKED(audiopad)) {
    qLog(Warning) << "audiopad is already linked, unlinking old pad";
    GstUnlinkSinkPad(audiopad);
  }

  gst_pad_link(pad, audiopad);
  gst_object_unref(audiopad);

}

GstFlowReturn WaveformPipeline::NewBufferCallback(GstAppSink *app_sink, gpointer self) {

  WaveformPipeline *instance = reinterpret_cast<WaveformPipeline*>(self);

  GstSample *sample = gst_app_sink_pull_sample(app_sink);
  // A null sample means the appsink is at EOS or flushing, not an error.
  // Returning GST_FLOW_ERROR here would inject a spurious error that can race with the legitimate EOS and flip a successful decode to a failure.
  if (!sample) return GST_FLOW_OK;

  // This callback runs on a GStreamer streaming thread.
  // Skip processing once the pipeline has been stopped: the worker thread may already be tearing down builder_ in Finish(), and touching it here would be a data race / use-after-free.
  // The sample is still unref'd below.
  if (instance->running_) {
    GstBuffer *buffer = gst_sample_get_buffer(sample);
    if (buffer && instance->builder_) {
      GstMapInfo map;
      if (gst_buffer_map(buffer, &map, GST_MAP_READ)) {
        instance->has_audio_ = true;
        instance->builder_->AddSamples(reinterpret_cast<const qint16*>(map.data), static_cast<qsizetype>(map.size / sizeof(qint16)));
        gst_buffer_unmap(buffer, &map);
      }
    }
  }
  gst_sample_unref(sample);

  return GST_FLOW_OK;

}

GstBusSyncReply WaveformPipeline::BusCallbackSync(GstBus *bus, GstMessage *message, gpointer self) {

  Q_UNUSED(bus)

  // The pipeline is started from a thread with the idle priority, so with older GLib its streaming threads need their own threads.
  GstSetBackgroundTaskPool(message);

  // The streaming threads read the file, so they get the idle I/O priority like the thread of the pipeline, also when the pipeline is not running anymore, so it's reset when they leave.
  GstSetStreamingThreadIOPriority(message, Utilities::IoPriority::IOPRIO_CLASS_IDLE);

  WaveformPipeline *instance = reinterpret_cast<WaveformPipeline*>(self);

  // Errors are remembered before checking if the pipeline is running, the end of the stream can stop the pipeline in another thread just before the error arrives.
  if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR) {
    instance->error_received_ = true;
  }

  if (!instance->running_) return GST_BUS_PASS;

  if (!instance->has_audio_ && instance->restarts_ < kMaxRestarts && (GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS || GstMessageIsNotLinkedError(message))) {
    if (instance->running_.exchange(false)) {
      ++instance->restarts_;
      QMetaObject::invokeMethod(instance, "Restart", Qt::QueuedConnection);
    }
    return GST_BUS_PASS;
  }

  switch (GST_MESSAGE_TYPE(message)) {
    case GST_MESSAGE_EOS:
      instance->Stop(true);
      break;

    case GST_MESSAGE_ERROR:
      instance->ReportError(message);
      instance->Stop(false);
      break;

    default:
      break;
  }

  return GST_BUS_PASS;

}

void WaveformPipeline::Stop(const bool success) {

  // The end of the stream and errors can arrive in different streaming threads, only the first one that stops the pipeline finishes it.
  if (!running_.exchange(false)) return;

  QMetaObject::invokeMethod(this, "Finish", Qt::QueuedConnection, Q_ARG(bool, success));

}

void WaveformPipeline::Finish(const bool success) {

  Q_ASSERT(QThread::currentThread() == thread());
  Q_ASSERT(QThread::currentThread() != qApp->thread());

  // Tear down the pipeline first.
  // Setting it to GST_STATE_NULL joins the GStreamer streaming threads, so NewBufferCallback can no longer be running and the builder_.reset() below cannot race with it.
  Cleanup();

  // After joining the streaming threads, so an error that arrived while the end of the stream finished the pipeline is not missed.
  success_ = success && !error_received_;

  if (builder_) {
    data_ = builder_->Finish(WaveformBuilder::kWaveformBaseCount);
    builder_.reset();
  }

  if (success_ && !WaveformBuilder::IsValidBlob(data_)) {
    success_ = false;
    data_.clear();
  }

  finished_ = true;
  Q_EMIT Finished(success_);

}

// Tears down the GStreamer pipeline synchronously.
// Must be invoked on the worker thread (where the pipeline lives), e.g. via a BlockingQueuedConnection from WaveformLoader's destructor, so an in-flight decode is stopped on its own thread instead of being abandoned or torn down on the GUI thread.
void WaveformPipeline::Shutdown() {

  Q_ASSERT(QThread::currentThread() == thread());

  Cleanup();

}

void WaveformPipeline::Cleanup() {

  running_ = false;
  seek_timer_->stop();

  if (pipeline_) {
    GstBus *bus = gst_pipeline_get_bus(GST_PIPELINE(pipeline_));
    if (bus) {
      // The streaming threads leave when the pipeline is stopped below, so the handler for the I/O priority is kept, the threads go back to the thread pool, which playback also uses.
      gst_bus_set_sync_handler(bus, GstStreamingThreadIOPriorityBusSyncHandler, GINT_TO_POINTER(static_cast<int>(Utilities::IoPriority::IOPRIO_CLASS_IDLE)), nullptr);
      gst_object_unref(bus);
    }

    gst_element_set_state(pipeline_, GST_STATE_NULL);
    gst_object_unref(pipeline_);
    pipeline_ = nullptr;
  }

}
