/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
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

#ifndef SONGLOADERINSERTER_H
#define SONGLOADERINSERTER_H

#include "config.h"

#include <atomic>

#include <QObject>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QUuid>

#include "includes/shared_ptr.h"
#include "core/song.h"

class TaskManager;
class UrlHandlers;
class Player;
class TaggerClient;
class SongLoader;
class CollectionBackendInterface;
class Playlist;

class SongLoaderInserter : public QObject {
  Q_OBJECT

 public:
  explicit SongLoaderInserter(const SharedPtr<TaskManager> task_manager,
                              const SharedPtr<TaggerClient> tagger_client,
                              const SharedPtr<UrlHandlers> url_handlers,
                              const SharedPtr<CollectionBackendInterface> collection_backend,
                              QObject *parent = nullptr);

  ~SongLoaderInserter() override;

  void Load(Playlist *destination, const int row, const bool play_now, const bool enqueue, const bool enqueue_next, const QList<QUrl> &urls, const bool signal = false, const bool new_playlist = false);
  void LoadAudioCD(Playlist *destination, const int row, const bool play_now, const bool enqueue, const bool enqueue_next);
  void LoadMetadata(Playlist *destination, const SongList &songs, const QSet<QUuid> &uuids);

 Q_SIGNALS:
  void Error(const QString &message);
  void PreloadFinished();
  void EffectiveLoadFinished(const SongList &songs);

 private Q_SLOTS:
  void ReleaseDestination();
  void CancelInserts();
  void AudioCDTracksLoadedSlot();
  void AudioCDTracksUpdatedSlot();
  void AudioCDLoadingFinishedSlot(const bool success);
  void InsertSongs();
  void UpdateItems(const SongList &songs);

 private:
  void AsyncLoad();
  void AsyncLoadMetadata(SongLoader *loader);
  void CollectLoadedSongs();
  void ReportErrors(const QStringList &errors);
  void ReportNoSongs();

 private:
  const SharedPtr<TaskManager> task_manager_;
  const SharedPtr<TaggerClient> tagger_client_;
  const SharedPtr<UrlHandlers> url_handlers_;
  const SharedPtr<CollectionBackendInterface> collection_backend_;

  Playlist *destination_;
  int row_;
  bool play_now_;
  bool enqueue_;
  bool enqueue_next_;
  bool signal_;
  bool new_playlist_;
  std::atomic<bool> cancelled_;
  bool load_metadata_first_;
  bool errors_reported_;
  std::atomic<bool> destination_released_;

  QList<QUrl> urls_;
  SongList songs_;
  QString playlist_name_;
  QSet<QUuid> inserted_uuids_;

  QList<SongList> loaded_songs_;
  QList<SongLoader*> pending_;
  QList<qsizetype> pending_positions_;
};

#endif  // SONGLOADERINSERTER_H
