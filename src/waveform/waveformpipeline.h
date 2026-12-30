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

#ifndef WAVEFORMPIPELINE_H
#define WAVEFORMPIPELINE_H

#include <atomic>
#include <functional>

#include <glib.h>
#include <glib-object.h>
#include <gst/gst.h>
#include <gst/app/gstappsink.h>

#include <QObject>
#include <QByteArray>
#include <QUrl>
#include <QSharedPointer>

#include "includes/scoped_ptr.h"

class QTimer;
class WaveformBuilder;

class WaveformPipeline : public QObject {
  Q_OBJECT

 public:
  explicit WaveformPipeline(const QUrl &url, QObject *parent = nullptr);
  ~WaveformPipeline() override;

  bool success() const { return success_; }
  const QByteArray &data() const { return data_; }

  void NotifyFinished(QObject *context, const std::function<void()> &callback);

  Q_INVOKABLE void Start();

  Q_INVOKABLE void Shutdown();

 Q_SIGNALS:
  void Finished(const bool success);

 private:
  GstElement *CreateElement(const QByteArray &factory_name);

  void ReportError(GstMessage *msg);
  void Stop(const bool success);
  Q_INVOKABLE void Finish(const bool success);
  Q_INVOKABLE void Restart();
  void SeekToStart();
  void Cleanup();

  static void NewPadCallback(GstElement *element, GstPad *pad, gpointer self);
  static GstFlowReturn NewBufferCallback(GstAppSink *app_sink, gpointer self);
  static GstBusSyncReply BusCallbackSync(GstBus *bus, GstMessage *message, gpointer self);

 private:
  QUrl url_;
  GstElement *pipeline_;
  GstElement *convert_element_;

  ScopedPtr<WaveformBuilder> builder_;

  bool success_;
  std::atomic<bool> running_;
  std::atomic<bool> error_received_;
  std::atomic<bool> finished_;
  std::atomic<bool> has_audio_;
  std::atomic<int> restarts_;
  QTimer *seek_timer_;
  QByteArray data_;
};

using WaveformPipelinePtr = QSharedPointer<WaveformPipeline>;

#endif  // WAVEFORMPIPELINE_H
