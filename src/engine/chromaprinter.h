/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2012, David Sansome <me@davidsansome.com>
 * Copyright 2019-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef CHROMAPRINTER_H
#define CHROMAPRINTER_H

#include "config.h"

#include <glib.h>
#include <gst/gst.h>
#include <gst/app/gstappsink.h>

#include <QtGlobal>
#include <QString>
#include <QUrl>
#include <QBuffer>
#include <QMutex>

class Chromaprinter {
  friend class ChromaprinterTest;

 public:
  explicit Chromaprinter(const QUrl &url);
  explicit Chromaprinter(const QString &filename);

  QString CreateFingerprint();

  QString CreateFullFingerprint();

  QString LastError() const;

 private:
  QString CreateFingerprintInternal(const bool legacy);

  static GstElement *CreateElement(const QString &factory_name, GstElement *bin = nullptr);
  static bool IsNotLinkedError(GstMessage *msg);
  static void NewPadCallback(GstElement *element, GstPad *pad, gpointer data);
  static GstFlowReturn NewBufferCallback(GstAppSink *app_sink, gpointer self);

  void ClearLastError();
  void SetLastError(const QString &error);
  void SetLastErrorIfEmpty(const QString &error);
  QString TrimmedLastError() const;

 private:
  QUrl url_;
  QString last_error_;
  mutable QMutex mutex_last_error_;
  QMutex mutex_state_;
  int sample_rate_;
  int channels_;
  int max_pcm_seconds_;
  qint64 max_pcm_bytes_;
  bool pcm_format_missing_;
  bool pcm_limit_reached_;
  int timeout_ms_;
  int legacy_stalled_timeout_ms_;

  GstElement *convert_element_;

  QBuffer buffer_;
};

#endif  // CHROMAPRINTER_H
