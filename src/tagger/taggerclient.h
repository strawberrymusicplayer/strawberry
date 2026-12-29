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
  // Stops processing the requests reading files when the application starts exiting, the requests writing to files are still processed until the tagger exits.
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
  // Reads the tags from the file, changes them with update_song, and writes them, so only the changed tags are written, the other tags are kept as they are in the file.
  // update_song is called in the tagger thread, it returns false when the tags can't be changed, then the file is not written.
  // The file is read when the request is processed, after the requests enqueued before, and the request is processed when exiting like the other writes.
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
  // A file is locked for writing while writing its tags, and for reading while reading it, the blocking functions are also called from other threads than the queued requests, like the GUI thread.
  // Two writes to the same file at once can corrupt it, and on Windows a file which is open for reading can't be opened for writing, and the other way around, so a read at the same time makes the write fail.
  // Each file has its own lock, so reading a file doesn't wait for writing another file, which can take long for large files.
  mutable TaggerFileLocks file_locks_;
  TaggerTagLib tagger_;
  TaggerGME gmereader_;
  // Set when exiting, the requests reading files are dropped, but the requests writing to files are still processed, so changes to the tags are not lost.
  std::atomic<bool> abort_;
  // Set when the tagger exited and moved back to the original thread.
  std::atomic<bool> exited_;
  std::atomic<bool> processing_;
};

#endif  // TAGGERCLIENT_H
