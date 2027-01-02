/*
 * Strawberry Music Player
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

#ifndef TAGGERCLIENT_H
#define TAGGERCLIENT_H

#include "config.h"

#include <atomic>
#include <functional>

#include <QObject>
#include <QList>
#include <QQueue>
#include <QString>
#include <QImage>
#include <QMutex>

#include "core/song.h"

#include "taggertaglib.h"
#include "taggergme.h"
#include "taggerfilelocks.h"
#include "taggerrequest.h"
#include "taggerresult.h"
#include "taggerreply.h"
#include "taggerreadfilereply.h"
#include "taggerreadstreamreply.h"
#include "taggerloadcoverdatareply.h"
#include "taggerloadcoverimagereply.h"
#include "savetagsoptions.h"
#include "savetagcoverdata.h"
#include "tagid3v2version.h"

class QThread;
class Song;

class TaggerClient : public QObject {
  Q_OBJECT

 public:
  explicit TaggerClient(QObject *parent = nullptr);

  void Start();
  void AbortReads();
  void ExitAsync();

  using SaveOption = SaveTagsOption;
  using SaveOptions = SaveTagsOptions;

  bool IsMediaFileBlocking(const QString &filename) const;
  [[nodiscard]] TaggerReplyPtr IsMediaFileAsync(const QString &filename);

  TaggerResult ReadFileBlocking(const QString &filename, Song &song);
  [[nodiscard]] TaggerReadFileReplyPtr ReadFileAsync(const QString &filename, const Song &song = Song());

#ifdef HAVE_STREAMTAGREADER
  TaggerResult ReadStreamBlocking(const QUrl &url, const QString &filename, const quint64 size, const quint64 mtime, const QString &token_type, const QString &access_token, Song &song);
  [[nodiscard]] TaggerReadStreamReplyPtr ReadStreamAsync(const QUrl &url, const QString &filename, const quint64 size, const quint64 mtime, const QString &token_type, const QString &access_token);
#endif

  TaggerResult WriteFileBlocking(const QString &filename, const Song &song, const SaveTagsOptions save_tags_options = SaveTagsOption::Tags, const SaveTagCoverData &save_tag_cover_data = SaveTagCoverData(), const TagID3v2Version tag_id3v2_version = TagID3v2Version::Default);
  TaggerResult WriteFileBlocking(const QString &filename, const std::function<bool(Song &song)> &get_song, const SaveTagsOptions save_tags_options);
  [[nodiscard]] TaggerReplyPtr WriteFileAsync(const QString &filename, const Song &song, const SaveTagsOptions save_tags_options = SaveTagsOption::Tags, const SaveTagCoverData &save_tag_cover_data = SaveTagCoverData(), const TagID3v2Version tag_id3v2_version = TagID3v2Version::Default);
  [[nodiscard]] TaggerReplyPtr UpdateFileAsync(const QString &filename, const std::function<bool(Song &song)> &update_song);

  TaggerResult LoadCoverDataBlocking(const QString &filename, QByteArray &data);
  TaggerResult LoadCoverImageBlocking(const QString &filename, QImage &image);
  [[nodiscard]] TaggerLoadCoverDataReplyPtr LoadCoverDataAsync(const QString &filename);
  [[nodiscard]] TaggerLoadCoverImageReplyPtr LoadCoverImageAsync(const QString &filename);

  TaggerResult SaveCoverBlocking(const QString &filename, const SaveTagCoverData &save_tag_cover_data);
  [[nodiscard]] TaggerReplyPtr SaveCoverAsync(const QString &filename, const SaveTagCoverData &save_tag_cover_data);

  [[nodiscard]] TaggerReplyPtr SaveSongPlaycountAsync(const QString &filename, const uint playcount);
  TaggerResult SaveSongPlaycountBlocking(const QString &filename, const uint playcount);

  [[nodiscard]] TaggerReplyPtr SaveSongRatingAsync(const QString &filename, const float rating);
  TaggerResult SaveSongRatingBlocking(const QString &filename, const float rating);

  [[nodiscard]] TaggerReplyPtr SaveSongLyricsAsync(const QString &filename, const QString &lyrics);
  TaggerResult SaveSongLyricsBlocking(const QString &filename, const QString &lyrics);

  [[nodiscard]] TaggerReplyPtr SaveSongSyncedLyricsAsync(const QString &filename, const QString &synced_lyrics);
  TaggerResult SaveSongSyncedLyricsBlocking(const QString &filename, const QString &synced_lyrics);

  // can_save is called in the tagger thread when the request is processed, the file is not written if it returns false, then the result is Canceled.
  [[nodiscard]] TaggerReplyPtr SaveSongLyricsTranslationAsync(const QString &filename, const QString &translation, const std::function<bool()> &can_save = std::function<bool()>());
  TaggerResult SaveSongLyricsTranslationBlocking(const QString &filename, const QString &translation);
  TaggerResult LoadSongLyricsTranslationBlocking(const QString &filename, QString &translation) const;

 private:
  bool HaveRequests() const;
  void EnqueueRequest(TaggerRequestPtr request);
  TaggerRequestPtr DequeueRequest();
  void ProcessRequestsAsync();
  void ProcessRequest(TaggerRequestPtr request);
  static bool IsWriteRequest(TaggerRequestPtr request);
  static bool UseGMEReader(const QString &filename, const TaggerResult &taglib_result);

 Q_SIGNALS:
  void ExitFinished();

 private Q_SLOTS:
  void Exit();
  void ProcessRequests();

 public Q_SLOTS:
  void SaveSongsPlaycountAsync(const SongList &songs);
  void SaveSongsRatingAsync(const SongList &songs);

 private:
  QThread *original_thread_;
  QQueue<TaggerRequestPtr> requests_;
  mutable QMutex mutex_requests_;
  mutable TaggerFileLocks file_locks_;
  TaggerTagLib tagger_;
  TaggerGME gmereader_;
  std::atomic<bool> abort_;
  std::atomic<bool> exited_;
  std::atomic<bool> processing_;
};

#endif  // TAGGERCLIENT_H
