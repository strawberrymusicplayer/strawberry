/*
 * Strawberry Music Player
 * Copyright 2025, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef TAGGERREADSTREAMREPLY_H
#define TAGGERREADSTREAMREPLY_H

#include <QString>
#include <QUrl>
#include <QSharedPointer>

#include "core/song.h"
#include "taggerreply.h"
#include "taggerresult.h"

class TaggerReadStreamReply : public TaggerReply {
  Q_OBJECT

 public:
  explicit TaggerReadStreamReply(const QUrl &url, const QString &_filename, QObject *parent = nullptr);

  void Finish() override;

  Song song() const { return song_; }
  void set_song(const Song &song) { song_ = song; }

 Q_SIGNALS:
  void Finished(const QUrl &url, const Song &song, const TaggerResult &result);

 private Q_SLOTS:
  void EmitFinished() override;

 private:
  Song song_;
  QUrl url_;
};

using TaggerReadStreamReplyPtr = QSharedPointer<TaggerReadStreamReply>;

#endif  // TAGGERREADSTREAMREPLY_H
