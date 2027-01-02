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

#include "config.h"

#include <QtGlobal>
#include <QObject>
#include <QThread>
#include <QMutex>
#include <QByteArray>
#include <QString>
#include <QUrl>
#include <QFileInfo>
#include <QImage>
#include <QScopeGuard>

#include "core/logging.h"
#include "core/song.h"

#include "taggerclient.h"
#include "taggertaglib.h"
#include "taggerresult.h"
#include "taggerrequest.h"
#include "taggerismediafilerequest.h"
#include "taggerreadfilerequest.h"
#include "taggerreadstreamrequest.h"
#include "taggerwritefilerequest.h"
#include "taggerloadcoverdatarequest.h"
#include "taggerloadcoverimagerequest.h"
#include "taggersavecoverrequest.h"
#include "taggersaveplaycountrequest.h"
#include "taggersaveratingrequest.h"
#include "taggersavelyricsrequest.h"
#include "taggerreply.h"
#include "taggerreadfilereply.h"
#include "taggerreadstreamreply.h"
#include "taggerloadcoverdatareply.h"
#include "taggerloadcoverimagereply.h"
#include "tagid3v2version.h"

using std::dynamic_pointer_cast;
using namespace Qt::Literals::StringLiterals;

TaggerClient::TaggerClient(QObject *parent)
    : QObject(parent),
      original_thread_(thread()),
      abort_(false),
      exited_(false),
      processing_(false) {

  setObjectName(QLatin1String(QObject::metaObject()->className()));

}

// Stops processing the requests reading files when the application starts exiting, the requests writing to files are still processed until the tagger exits.
void TaggerClient::AbortReads() {

  abort_ = true;

}

void TaggerClient::ExitAsync() {

  Q_ASSERT(QThread::currentThread() != thread());

  abort_ = true;
  QMetaObject::invokeMethod(this, &TaggerClient::Exit, Qt::QueuedConnection);

}

void TaggerClient::Exit() {

  Q_ASSERT(QThread::currentThread() == thread());

  // Write the requests queued after the requests were last processed, before moving to the original thread.
  // exited_ is set under the same lock as the queue when it's empty, so the requests enqueued before are written here, and the requests after are written directly by EnqueueRequest(), in order.
  for (;;) {
    TaggerRequestPtr request;
    {
      QMutexLocker l(&mutex_requests_);
      if (requests_.isEmpty()) {
        exited_ = true;
        break;
      }
      request = requests_.dequeue();
    }
    if (IsWriteRequest(request)) {
      ProcessRequest(request);
    }
  }

  moveToThread(original_thread_);
  Q_EMIT ExitFinished();

}

bool TaggerClient::HaveRequests() const {

  Q_ASSERT(QThread::currentThread() == thread());

  {
    QMutexLocker l(&mutex_requests_);
    return !requests_.isEmpty();
  }

}

void TaggerClient::EnqueueRequest(TaggerRequestPtr request) {

  Q_ASSERT(exited_ || QThread::currentThread() != thread());

  // When exiting, the requests reading files are not processed, and their replies are not finished.
  if (abort_.load() && !IsWriteRequest(request)) return;

  // After exiting, the requests are no longer processed in the tagger thread, so the requests writing to files are processed directly.
  // For example when a write finished during exiting and the file is then read again, or written to again.
  // exited_ is checked under the same lock as Exit() sets it, so a request is either enqueued and written by Exit(), or written directly after the queued requests were written.
  bool process_directly = false;
  {
    QMutexLocker l(&mutex_requests_);
    if (exited_.load()) {
      process_directly = true;
    }
    else {
      requests_.enqueue(request);
    }
  }

  if (process_directly) {
    ProcessRequest(request);
    return;
  }

  // Atomically claim the "processing" flag false → true.
  // The thread that wins the transition is responsible for kicking off ProcessRequests; the others can rely on the in-flight processor draining the queue.
  bool expected = false;
  if (processing_.compare_exchange_strong(expected, true)) {
    ProcessRequestsAsync();
  }

}

TaggerRequestPtr TaggerClient::DequeueRequest() {

  Q_ASSERT(QThread::currentThread() == thread());

  {
    QMutexLocker l(&mutex_requests_);
    if (requests_.isEmpty()) return TaggerRequestPtr();
    return requests_.dequeue();
  }

}

void TaggerClient::ProcessRequestsAsync() {

  // The request could have been enqueued just before exiting, then Exit() wrote it, and the tagger moved to the thread calling this.
  Q_ASSERT(exited_ || QThread::currentThread() != thread());

  QMetaObject::invokeMethod(this, &TaggerClient::ProcessRequests, Qt::QueuedConnection);

}

void TaggerClient::ProcessRequests() {

  Q_ASSERT(QThread::currentThread() == thread());

  // processing_ was already set to true by the EnqueueRequest CAS that scheduled this invocation, so we own the flag here.

  for (;;) {
    while (HaveRequests()) {
      TaggerRequestPtr request = DequeueRequest();
      // When exiting, only the requests writing to files are processed, the replies of the other requests are not finished.
      if (abort_.load() && !IsWriteRequest(request)) continue;
      ProcessRequest(request);
    }

    // Drop the flag, then re-check the queue to close the race where a producer enqueues *after* HaveRequests() returned false
    // but *before* we released the flag — without this, that producer's CAS would fail (it'd see processing_=true) and the request would never be drained.
    processing_ = false;
    if (!HaveRequests()) return;

    // Something arrived. Try to reclaim the flag; if a producer beat us to it, they will drive the next ProcessRequests invocation themselves.
    bool expected = false;
    if (!processing_.compare_exchange_strong(expected, true)) return;
  }

}

bool TaggerClient::IsWriteRequest(TaggerRequestPtr request) {

  return dynamic_pointer_cast<TaggerWriteFileRequest>(request) ||
         dynamic_pointer_cast<TaggerSaveCoverRequest>(request) ||
         dynamic_pointer_cast<TaggerSavePlaycountRequest>(request) ||
         dynamic_pointer_cast<TaggerSaveRatingRequest>(request) ||
         dynamic_pointer_cast<TaggerSaveLyricsRequest>(request);

}

void TaggerClient::ProcessRequest(TaggerRequestPtr request) {

  Q_ASSERT(exited_ || QThread::currentThread() == thread());

  TaggerReplyPtr reply = request->reply;

  TaggerResult result;

  if (TaggerIsMediaFileRequestPtr is_media_file_request = dynamic_pointer_cast<TaggerIsMediaFileRequest>(request)) {
    const TaggerFileLocks::Locker l(&file_locks_, is_media_file_request->filename, TaggerFileLocks::Mode::Read);
    result = tagger_.IsMediaFile(is_media_file_request->filename);
    if (UseGMEReader(is_media_file_request->filename, result)) {
      result = gmereader_.IsMediaFile(is_media_file_request->filename);
    }
  }
  else if (TaggerReadFileRequestPtr read_file_request = dynamic_pointer_cast<TaggerReadFileRequest>(request)) {
    Song song = read_file_request->song;
    result = ReadFileBlocking(read_file_request->filename, song);
    if (result.success()) {
      if (TaggerReadFileReplyPtr read_file_reply = qSharedPointerDynamicCast<TaggerReadFileReply>(reply)) {
        read_file_reply->set_song(song);
      }
    }
  }
#ifdef HAVE_STREAMTAGREADER
  else if (TaggerReadStreamRequestPtr read_stream_request = dynamic_pointer_cast<TaggerReadStreamRequest>(request)) {
    Song song;
    result = ReadStreamBlocking(read_stream_request->url, read_stream_request->filename, read_stream_request->size, read_stream_request->mtime, read_stream_request->token_type, read_stream_request->access_token, song);
    if (result.success()) {
      if (TaggerReadStreamReplyPtr read_stream_reply = qSharedPointerDynamicCast<TaggerReadStreamReply>(reply)) {
        read_stream_reply->set_song(song);
      }
    }
  }
#endif  // HAVE_STREAMTAGREADER
  else if (TaggerWriteFileRequestPtr write_file_request = dynamic_pointer_cast<TaggerWriteFileRequest>(request)) {
    if (write_file_request->update_song) {
      // The file is read and written under the same lock as the other writes, so a write from another thread in between is not overwritten with the tags read before it.
      const TaggerFileLocks::Locker l(&file_locks_, write_file_request->filename, TaggerFileLocks::Mode::Write);
      // Read without the values of a song, so the tags which are not in the file are not written.
      Song song;
      result = tagger_.ReadFile(write_file_request->filename, song);
      if (result.success()) {
        if (write_file_request->update_song(song)) {
          result = tagger_.WriteFile(write_file_request->filename, song, write_file_request->save_tags_options, write_file_request->save_tag_cover_data, write_file_request->tag_id3v2_version);
        }
        else {
          result = TaggerResult(TaggerResult::ErrorCode::Unsupported);
        }
      }
    }
    else {
      result = WriteFileBlocking(write_file_request->filename, write_file_request->song, write_file_request->save_tags_options, write_file_request->save_tag_cover_data, write_file_request->tag_id3v2_version);
    }
  }
  else if (TaggerLoadCoverDataRequestPtr load_cover_data_request = dynamic_pointer_cast<TaggerLoadCoverDataRequest>(request)) {
    QByteArray cover_data;
    result = LoadCoverDataBlocking(load_cover_data_request->filename, cover_data);
    if (result.success()) {
      if (TaggerLoadCoverDataReplyPtr load_cover_data_reply = qSharedPointerDynamicCast<TaggerLoadCoverDataReply>(reply)) {
        load_cover_data_reply->set_data(cover_data);
      }
    }
  }
  else if (TaggerLoadCoverImageRequestPtr load_cover_image_request = dynamic_pointer_cast<TaggerLoadCoverImageRequest>(request)) {
    QImage cover_image;
    result = LoadCoverImageBlocking(load_cover_image_request->filename, cover_image);
    if (result.success()) {
      if (TaggerLoadCoverImageReplyPtr load_cover_image_reply = qSharedPointerDynamicCast<TaggerLoadCoverImageReply>(reply)) {
        load_cover_image_reply->set_image(cover_image);
      }
    }
  }
  else if (TaggerSaveCoverRequestPtr save_cover_request = dynamic_pointer_cast<TaggerSaveCoverRequest>(request)) {
    result = SaveCoverBlocking(save_cover_request->filename, save_cover_request->save_tag_cover_data);
  }
  else if (TaggerSavePlaycountRequestPtr save_playcount_request = dynamic_pointer_cast<TaggerSavePlaycountRequest>(request)) {
    result = SaveSongPlaycountBlocking(save_playcount_request->filename, save_playcount_request->playcount);
  }
  else if (TaggerSaveRatingRequestPtr save_rating_request = dynamic_pointer_cast<TaggerSaveRatingRequest>(request)) {
    result = SaveSongRatingBlocking(save_rating_request->filename, save_rating_request->rating);
  }
  else if (TaggerSaveLyricsRequestPtr save_lyrics_request = dynamic_pointer_cast<TaggerSaveLyricsRequest>(request)) {
    if (save_lyrics_request->can_save && !save_lyrics_request->can_save()) {
      result = TaggerResult::ErrorCode::Canceled;
    }
    else if (save_lyrics_request->translation) {
      result = SaveSongLyricsTranslationBlocking(save_lyrics_request->filename, save_lyrics_request->lyrics);
    }
    else if (save_lyrics_request->synced) {
      result = SaveSongSyncedLyricsBlocking(save_lyrics_request->filename, save_lyrics_request->lyrics);
    }
    else {
      result = SaveSongLyricsBlocking(save_lyrics_request->filename, save_lyrics_request->lyrics);
    }
  }
  else {
    result = TaggerResult::ErrorCode::Unsupported;
    qLog(Error) << "Unknown tagger request type";
  }

  reply->set_result(result);

  reply->Finish();

}

bool TaggerClient::UseGMEReader(const QString &filename, const TaggerResult &taglib_result) {
  return (taglib_result.error_code == TaggerResult::ErrorCode::FileOpenError || taglib_result.error_code == TaggerResult::ErrorCode::Unsupported) && GME::IsSupportedFormat(QFileInfo(filename));
}

bool TaggerClient::IsMediaFileBlocking(const QString &filename) const {

  Q_ASSERT(QThread::currentThread() != thread());

  const TaggerFileLocks::Locker l(&file_locks_, filename, TaggerFileLocks::Mode::Read);
  return tagger_.IsMediaFile(filename).success() || gmereader_.IsMediaFile(filename).success();

}

TaggerReplyPtr TaggerClient::IsMediaFileAsync(const QString &filename) {

  Q_ASSERT(exited_ || QThread::currentThread() != thread());

  TaggerReplyPtr reply = TaggerReply::Create<TaggerReply>(filename);

  TaggerIsMediaFileRequestPtr request = TaggerIsMediaFileRequest::Create(filename);
  request->reply = reply;
  request->filename = filename;

  EnqueueRequest(request);

  return reply;

}

TaggerResult TaggerClient::ReadFileBlocking(const QString &filename, Song &song) {

  const TaggerFileLocks::Locker l(&file_locks_, filename, TaggerFileLocks::Mode::Read);
  const TaggerResult result = tagger_.ReadFile(filename, song);
  if (UseGMEReader(filename, result)) {
    return gmereader_.ReadFile(filename, song);
  }

  return result;

}

TaggerReadFileReplyPtr TaggerClient::ReadFileAsync(const QString &filename, const Song &song) {

  Q_ASSERT(exited_ || QThread::currentThread() != thread());

  TaggerReadFileReplyPtr reply = TaggerReply::Create<TaggerReadFileReply>(filename);

  TaggerReadFileRequestPtr request = TaggerReadFileRequest::Create(filename);
  request->reply = reply;
  request->filename = filename;
  request->song = song;

  EnqueueRequest(request);

  return reply;

}

#ifdef HAVE_STREAMTAGREADER
TaggerResult TaggerClient::ReadStreamBlocking(const QUrl &url, const QString &filename, const quint64 size, const quint64 mtime, const QString &token_type, const QString &access_token, Song &song) {

  return tagger_.ReadStream(url, filename, size, mtime, token_type, access_token, song);

}

TaggerReadStreamReplyPtr TaggerClient::ReadStreamAsync(const QUrl &url, const QString &filename, const quint64 size, const quint64 mtime, const QString &token_type, const QString &access_token) {

  Q_ASSERT(exited_ || QThread::currentThread() != thread());

  TaggerReadStreamReplyPtr reply = TaggerReply::Create<TaggerReadStreamReply>(url, filename);

  TaggerReadStreamRequestPtr request = TaggerReadStreamRequest::Create(url, filename);
  request->reply = reply;
  request->size = size;
  request->mtime = mtime;
  request->token_type = token_type;
  request->access_token = access_token;

  EnqueueRequest(request);

  return reply;

}
#endif  // HAVE_STREAMTAGREADER

TaggerResult TaggerClient::WriteFileBlocking(const QString &filename, const Song &song, const SaveTagsOptions save_tags_options, const SaveTagCoverData &save_tag_cover_data, const TagID3v2Version tag_id3v2_version) {

  const TaggerFileLocks::Locker l(&file_locks_, filename, TaggerFileLocks::Mode::Write);
  return tagger_.WriteFile(filename, song, save_tags_options, save_tag_cover_data, tag_id3v2_version);

}

TaggerResult TaggerClient::WriteFileBlocking(const QString &filename, const std::function<bool(Song &song)> &get_song, const SaveTagsOptions save_tags_options) {

  const TaggerFileLocks::Locker l(&file_locks_, filename, TaggerFileLocks::Mode::Write);
  Song song;
  if (!get_song(song)) {
    return TaggerResult::ErrorCode::Success;
  }

  return tagger_.WriteFile(filename, song, save_tags_options, SaveTagCoverData(), TagID3v2Version::Default);

}

TaggerReplyPtr TaggerClient::WriteFileAsync(const QString &filename, const Song &song, const SaveTagsOptions save_tags_options, const SaveTagCoverData &save_tag_cover_data, const TagID3v2Version tag_id3v2_version) {

  Q_ASSERT(exited_ || QThread::currentThread() != thread());

  TaggerReplyPtr reply = TaggerReply::Create<TaggerReply>(filename);

  TaggerWriteFileRequestPtr request = TaggerWriteFileRequest::Create(filename);
  request->reply = reply;
  request->filename = filename;
  request->song = song;
  request->save_tags_options = save_tags_options;
  request->save_tag_cover_data = save_tag_cover_data;
  request->tag_id3v2_version = tag_id3v2_version;

  EnqueueRequest(request);

  return reply;

}

// Reads the tags from the file, changes them with update_song, and writes them, so only the changed tags are written, the other tags are kept as they are in the file.
// update_song is called in the tagger thread, it returns false when the tags can't be changed, then the file is not written.
// The file is read when the request is processed, after the requests enqueued before, and the request is processed when exiting like the other writes.
TaggerReplyPtr TaggerClient::UpdateFileAsync(const QString &filename, const std::function<bool(Song &song)> &update_song) {

  Q_ASSERT(exited_ || QThread::currentThread() != thread());

  TaggerReplyPtr reply = TaggerReply::Create<TaggerReply>(filename);

  TaggerWriteFileRequestPtr request = TaggerWriteFileRequest::Create(filename);
  request->reply = reply;
  request->filename = filename;
  request->save_tags_options = SaveTagsOption::Tags;
  request->update_song = update_song;

  EnqueueRequest(request);

  return reply;

}

TaggerResult TaggerClient::LoadCoverDataBlocking(const QString &filename, QByteArray &data) {

  const TaggerFileLocks::Locker l(&file_locks_, filename, TaggerFileLocks::Mode::Read);
  return tagger_.LoadEmbeddedCover(filename, data);

}

TaggerResult TaggerClient::LoadCoverImageBlocking(const QString &filename, QImage &image) {

  QByteArray data;
  TaggerResult result = LoadCoverDataBlocking(filename, data);
  if (result.error_code == TaggerResult::ErrorCode::Success && data.isEmpty()) {
    image = QImage();
    return result;
  }
  if (result.error_code == TaggerResult::ErrorCode::Success && !image.loadFromData(data)) {
    result.error_code = TaggerResult::ErrorCode::CustomError;
    result.error_text = QObject::tr("Failed to load image from data for %1").arg(filename);
  }

  return result;

}

TaggerLoadCoverDataReplyPtr TaggerClient::LoadCoverDataAsync(const QString &filename) {

  Q_ASSERT(exited_ || QThread::currentThread() != thread());

  TaggerLoadCoverDataReplyPtr reply = TaggerReply::Create<TaggerLoadCoverDataReply>(filename);

  TaggerLoadCoverDataRequestPtr request = TaggerLoadCoverDataRequest::Create(filename);
  request->reply = reply;
  request->filename = filename;

  EnqueueRequest(request);

  return reply;

}

TaggerLoadCoverImageReplyPtr TaggerClient::LoadCoverImageAsync(const QString &filename) {

  Q_ASSERT(exited_ || QThread::currentThread() != thread());

  TaggerLoadCoverImageReplyPtr reply = TaggerReply::Create<TaggerLoadCoverImageReply>(filename);

  TaggerLoadCoverImageRequestPtr request = TaggerLoadCoverImageRequest::Create(filename);
  request->reply = reply;
  request->filename = filename;

  EnqueueRequest(request);

  return reply;

}

TaggerResult TaggerClient::SaveCoverBlocking(const QString &filename, const SaveTagCoverData &save_tag_cover_data) {

  const TaggerFileLocks::Locker l(&file_locks_, filename, TaggerFileLocks::Mode::Write);
  return tagger_.SaveEmbeddedCover(filename, save_tag_cover_data);

}

TaggerReplyPtr TaggerClient::SaveCoverAsync(const QString &filename, const SaveTagCoverData &save_tag_cover_data) {

  Q_ASSERT(exited_ || QThread::currentThread() != thread());

  TaggerReplyPtr reply = TaggerReply::Create<TaggerReply>(filename);

  TaggerSaveCoverRequestPtr request = TaggerSaveCoverRequest::Create(filename);
  request->reply = reply;
  request->filename = filename;
  request->save_tag_cover_data = save_tag_cover_data;

  EnqueueRequest(request);

  return reply;

}

TaggerReplyPtr TaggerClient::SaveSongPlaycountAsync(const QString &filename, const uint playcount) {

  Q_ASSERT(exited_ || QThread::currentThread() != thread());

  TaggerReplyPtr reply = TaggerReply::Create<TaggerReply>(filename);

  TaggerSavePlaycountRequestPtr request = TaggerSavePlaycountRequest::Create(filename);
  request->reply = reply;
  request->filename = filename;
  request->playcount = playcount;

  EnqueueRequest(request);

  return reply;

}

TaggerResult TaggerClient::SaveSongPlaycountBlocking(const QString &filename, const uint playcount) {

  const TaggerFileLocks::Locker l(&file_locks_, filename, TaggerFileLocks::Mode::Write);
  return tagger_.SaveSongPlaycount(filename, playcount);

}

void TaggerClient::SaveSongsPlaycountAsync(const SongList &songs) {

  Q_ASSERT(exited_ || QThread::currentThread() != thread());

  for (const Song &song : songs) {
    (void)SaveSongPlaycountAsync(song.url().toLocalFile(), song.playcount());
  }

}

TaggerResult TaggerClient::SaveSongRatingBlocking(const QString &filename, const float rating) {

  const TaggerFileLocks::Locker l(&file_locks_, filename, TaggerFileLocks::Mode::Write);
  return tagger_.SaveSongRating(filename, rating);

}

TaggerReplyPtr TaggerClient::SaveSongRatingAsync(const QString &filename, const float rating) {

  Q_ASSERT(exited_ || QThread::currentThread() != thread());

  TaggerReplyPtr reply = TaggerReply::Create<TaggerReply>(filename);

  TaggerSaveRatingRequestPtr request = TaggerSaveRatingRequest::Create(filename);
  request->reply = reply;
  request->filename = filename;
  request->rating = rating;

  EnqueueRequest(request);

  return reply;

}

void TaggerClient::SaveSongsRatingAsync(const SongList &songs) {

  Q_ASSERT(exited_ || QThread::currentThread() != thread());

  for (const Song &song : songs) {
    (void)SaveSongRatingAsync(song.url().toLocalFile(), song.rating());
  }

}

TaggerResult TaggerClient::SaveSongLyricsBlocking(const QString &filename, const QString &lyrics) {

  const TaggerFileLocks::Locker l(&file_locks_, filename, TaggerFileLocks::Mode::Write);
  return tagger_.SaveSongLyrics(filename, lyrics);

}

TaggerReplyPtr TaggerClient::SaveSongLyricsAsync(const QString &filename, const QString &lyrics) {

  Q_ASSERT(exited_ || QThread::currentThread() != thread());

  TaggerReplyPtr reply = TaggerReply::Create<TaggerReply>(filename);

  TaggerSaveLyricsRequestPtr request = TaggerSaveLyricsRequest::Create(filename);
  request->reply = reply;
  request->filename = filename;
  request->lyrics = lyrics;
  request->synced = false;

  EnqueueRequest(request);

  return reply;

}

TaggerResult TaggerClient::SaveSongSyncedLyricsBlocking(const QString &filename, const QString &synced_lyrics) {

  const TaggerFileLocks::Locker l(&file_locks_, filename, TaggerFileLocks::Mode::Write);
  return tagger_.SaveSongSyncedLyrics(filename, synced_lyrics);

}

TaggerReplyPtr TaggerClient::SaveSongSyncedLyricsAsync(const QString &filename, const QString &synced_lyrics) {

  Q_ASSERT(exited_ || QThread::currentThread() != thread());

  TaggerReplyPtr reply = TaggerReply::Create<TaggerReply>(filename);

  TaggerSaveLyricsRequestPtr request = TaggerSaveLyricsRequest::Create(filename);
  request->reply = reply;
  request->filename = filename;
  request->lyrics = synced_lyrics;
  request->synced = true;

  EnqueueRequest(request);

  return reply;

}

TaggerResult TaggerClient::SaveSongLyricsTranslationBlocking(const QString &filename, const QString &translation) {

  const TaggerFileLocks::Locker l(&file_locks_, filename, TaggerFileLocks::Mode::Write);
  return tagger_.SaveSongLyricsTranslation(filename, translation);

}

TaggerReplyPtr TaggerClient::SaveSongLyricsTranslationAsync(const QString &filename, const QString &translation, const std::function<bool()> &can_save) {

  Q_ASSERT(exited_ || QThread::currentThread() != thread());

  TaggerReplyPtr reply = TaggerReply::Create<TaggerReply>(filename);

  TaggerSaveLyricsRequestPtr request = TaggerSaveLyricsRequest::Create(filename);
  request->reply = reply;
  request->filename = filename;
  request->lyrics = translation;
  request->translation = true;
  request->can_save = can_save;

  EnqueueRequest(request);

  return reply;

}

TaggerResult TaggerClient::LoadSongLyricsTranslationBlocking(const QString &filename, QString &translation) const {

  const TaggerFileLocks::Locker l(&file_locks_, filename, TaggerFileLocks::Mode::Read);
  return tagger_.LoadSongLyricsTranslation(filename, translation);

}
