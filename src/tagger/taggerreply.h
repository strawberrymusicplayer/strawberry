/*
 * Strawberry Music Player
 * Copyright 2024-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef TAGGERREPLY_H
#define TAGGERREPLY_H

#include <QObject>
#include <QString>
#include <QUrl>
#include <QSharedPointer>

#include "taggerresult.h"

class TaggerReply : public QObject, public QEnableSharedFromThis<TaggerReply> {
  Q_OBJECT

 public:
  explicit TaggerReply(const QString &filename, QObject *parent = nullptr);
  virtual ~TaggerReply() override;

  // The reply is deleted with deleteLater(), since the last reference can be released in the tagger thread, and the reply belongs to the thread which created it.
  template<typename T>
  static QSharedPointer<T> Create(const QString &filename) {
    return QSharedPointer<T>(new T(filename), &QObject::deleteLater);
  }

  template<typename T>
  static QSharedPointer<T> Create(const QUrl &url, const QString &filename) {
    return QSharedPointer<T>(new T(url, filename), &QObject::deleteLater);
  }

  QString filename() const { return filename_; }

  TaggerResult result() const { return result_; }
  void set_result(const TaggerResult &result) { result_ = result; }

  bool finished() const { return finished_; }
  bool success() const { return result_.success(); }
  QString error() const { return result_.error_string(); }

  void Finish();

 Q_SIGNALS:
  void Finished(const QString &filename, const TaggerResult &result);

 private Q_SLOTS:
  virtual void EmitFinished();

 protected:
  const QString filename_;
  bool finished_;
  TaggerResult result_;

 private:
  // Keeps the reply until it has emitted Finished.
  QSharedPointer<TaggerReply> self_;
};

using TaggerReplyPtr = QSharedPointer<TaggerReply>;

#endif  // TAGGERREPLY_H
