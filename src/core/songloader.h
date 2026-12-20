/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef SONGLOADER_H
#define SONGLOADER_H

#include "config.h"

#include <memory>
#include <functional>
#include <atomic>
#include <glib.h>
#include <gst/gst.h>

#include <QtGlobal>
#include <QObject>
#include <QThreadPool>
#include <QMutex>
#include <QByteArray>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUrl>

#include "includes/shared_ptr.h"
#include "core/song.h"

class QTimer;
class UrlHandlers;
class TaggerClient;
class CollectionBackendInterface;
class PlaylistParser;
class ParserBase;
class CueParser;

#ifdef HAVE_AUDIOCD
class CDDASongLoader;
#endif

class SongLoader : public QObject {
  Q_OBJECT

 public:
  explicit SongLoader(const SharedPtr<UrlHandlers> url_handlers,
                      const SharedPtr<CollectionBackendInterface> collection_backend,
                      const SharedPtr<TaggerClient> tagger_client,
                      QObject *parent = nullptr);

  ~SongLoader() override;

  enum class Result {
    Success,
    Error,
    BlockingLoadRequired
  };

  const QUrl &url() const { return url_; }
  const SongList &songs() const { return songs_; }
  const QString &playlist_name() const { return playlist_name_; }

  int timeout() const { return timeout_; }
  void set_timeout(int msec) { timeout_ = msec; }

  // If Success is returned the songs are fully loaded. If BlockingLoadRequired is returned LoadFilenamesBlocking() needs to be called next.
  Result Load(const QUrl &url);
  // Loads the files with only filenames. When finished, songs() contains a complete list of all Song objects, but without metadata.
  // This method is blocking, do not call it from the UI thread.
  SongLoader::Result LoadFilenamesBlocking();
  // Completely load songs previously loaded with LoadFilenamesBlocking().
  // When finished, the Song objects in songs() contain metadata now. This method is blocking, do not call it from the UI thread.
  void LoadMetadataBlocking();
  // Only loads the metadata of the first song.
  void LoadFirstMetadataBlocking();
  // Completely loads a song which only has the filename, from the collection or the file. This method is blocking, do not call it from the UI thread.
  void EffectiveSongLoad(Song &song);
  Result LoadAudioCD();
  // Makes a blocking load in another thread return as soon as possible, the songs are then incomplete and should not be used.
  // This doesn't need the event loop of the thread of this object, so it also works when exiting.
  void Stop();

  QStringList errors() const;

 Q_SIGNALS:
  void AudioCDTracksLoaded();
  void AudioCDTracksUpdated();
  void AudioCDLoadingFinished(const bool success);
  void LoadRemoteFinished();

 private Q_SLOTS:
  void ScheduleTimeout();
  void Timeout();
  void StopTypefind();
  void ParserError(const QString &error);
  void AddError(const QString &error);

#ifdef HAVE_AUDIOCD
  void AudioCDTracksLoadErrorSlot(const QString &error);
  void AudioCDTracksLoadedSlot(const SongList &songs);
  void AudioCDTracksUpdatedSlot(const SongList &songs);
  void AudioCDLoadingFinishedSlot();
#endif  // HAVE_AUDIOCD

 private:
  enum class State {
    WaitingForType,
    WaitingForMagic,
    WaitingForData,
    Finished
  };

  Result LoadLocal(const QString &filename);
  SongList CollectionSongs(const QString &filename) const;
  SongLoader::Result LoadLocalAsync(const QString &filename);
  bool IsMediaFile(const QString &filename) const;
  // Loads the tracks of the CUE sheet of the media file to songs, the relative filenames in the CUE sheet are in the directory of the media file.
  // Without the collection lookup, the tracks are not replaced by the tracks in the collection, and the metadata of each media file is only read once.
  // Without reporting errors, a CUE sheet which can't be read and missing media files in it are not added to the errors.
  Result LoadCueSheet(const QString &media_filename, const QString &cue_filename, SongList &songs, const bool collection_lookup, const bool report_errors);
  void LoadLocalDirectory(const QString &filename);
  void LoadPlaylist(ParserBase *parser, const QString &filename);

  void AddAsRawStream();

  Result LoadRemote();

  // GStreamer callbacks
  static void TypeFound(GstElement *typefind, const uint probability, GstCaps *caps, void *self);
  static GstPadProbeReturn DataReady(GstPad *pad, GstPadProbeInfo *info, gpointer self);
  static GstBusSyncReply BusCallbackSync(GstBus *bus, GstMessage *msg, gpointer self);

  void ErrorMessageReceived(GstMessage *msg);
  void EndOfStreamReached();
  void MagicReady();
  bool IsPipelinePlaying();
  bool ChangeState(const State from, const State to);
  bool SetStateFinished();
  QUrl RedirectedUrl() const;
  void StopTypefindAsync(const bool success, const QString &error = QString());
  void CleanupPipeline();

  void ScheduleTimeoutAsync();

 private:
  static QSet<QString> sRawUriSchemes;

  QUrl url_;
  SongList songs_;
  QString playlist_name_;

  const SharedPtr<UrlHandlers> url_handlers_;
  const SharedPtr<CollectionBackendInterface> collection_backend_;
  const SharedPtr<TaggerClient> tagger_client_;
  QTimer *timeout_timer_;
  PlaylistParser *playlist_parser_;
  CueParser *cue_parser_;

  // For async loads
  std::function<Result()> preload_func_;
  QString mime_type_;
  QByteArray buffer_;
  ParserBase *parser_;
  // Changed from the GStreamer streaming thread and from the thread of this object.
  std::atomic<State> state_;
  int timeout_;

  SharedPtr<GstElement> pipeline_;
  GstElement *typefind_;
  gulong buffer_probe_cb_id_;
  std::atomic<bool> end_of_stream_;
  std::atomic<bool> stopped_;

  QThreadPool thread_pool_;
  // The errors are added from the thread loading the songs, which can be a concurrent thread, and from the thread of this object.
  mutable QMutex mutex_errors_;
  QStringList errors_;

  bool success_;
};

#endif  // SONGLOADER_H
