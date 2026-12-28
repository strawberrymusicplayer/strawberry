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

#ifndef PLAYLISTBACKEND_H
#define PLAYLISTBACKEND_H

#include "config.h"

#include <functional>

#include <QObject>
#include <QMutex>
#include <QHash>
#include <QList>
#include <QSet>
#include <QString>
#include <QFuture>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "core/sqlrow.h"
#include "playlistitem.h"
#include "playlistitemsavedata.h"
#include "smartplaylists/playlistgenerator.h"

class QThread;
class ScopedTransaction;
class Database;
class TaggerClient;

class PlaylistBackend : public QObject {
  Q_OBJECT

 public:
  Q_INVOKABLE explicit PlaylistBackend(const SharedPtr<Database> database,
                                       const SharedPtr<TaggerClient> tagger_client,
                                       const SharedPtr<CollectionBackend> collection_backend,
                                       QObject *parent = nullptr);

  struct Playlist {
    Playlist() : id(-1), favorite(false), last_played(0), dynamic_type(PlaylistGenerator::Type::None), sort_column(-1), sort_order(Qt::AscendingOrder) {}

    int id;
    QString name;
    QString ui_path;
    bool favorite;
    int last_played;
    QString special_type;
    PlaylistGenerator::Type dynamic_type;
    QString dynamic_backend;
    QByteArray dynamic_data;
    int sort_column;
    Qt::SortOrder sort_order;
  };
  using PlaylistList = QList<Playlist>;

  void Close();
  void ExitAsync();

  PlaylistList GetAllPlaylists();
  PlaylistList GetAllOpenPlaylists();
  PlaylistList GetAllFavoritePlaylists();
  // An error reading the playlist can't be told from a playlist without items, or one which doesn't exist, by the result, so success is set to false on errors.
  PlaylistBackend::Playlist GetPlaylist(const int id, bool *success = nullptr);

  // Reads the items, and the CUE sheets of the CUE tracks, see ReadPlaylistItems() and RestoreCueData().
  PlaylistItemPtrList GetPlaylistItems(const int playlist_id, bool *success = nullptr);
  // Reads the items from the database only, without reading the CUE sheets, which can be on a slow or unreachable network share.
  PlaylistItemPtrList ReadPlaylistItems(const int playlist_id, bool *success = nullptr);
  static bool HasCueData(const PlaylistItemPtrList &playlist_items);
  // Applies the metadata of the CUE sheets to the CUE tracks.
  // When is_canceled returns true, it stops before the next item, then the items after it are not restored.
  void RestoreCueData(PlaylistItemPtrList &playlist_items, const std::function<bool()> &is_canceled = nullptr);
  SongList GetPlaylistSongs(const int playlist_id, bool *success = nullptr);
  // The songs of the items, without the collection songs which were deleted from the collection.
  static SongList SongsFromItems(const PlaylistItemPtrList &playlist_items);
  // Reads the items like ReadPlaylistItems(), after the saves which are queued before it, and before a removal which is queued after it.
  // The future has no result if the items could not be read, or if the backend exits before they are read.
  QFuture<PlaylistItemPtrList> ReadPlaylistItemsAsync(const int playlist_id);

  // Saves the order of the open playlists, and marks the closed playlists as closed, other playlists are not changed.
  void SetPlaylistOrder(const QList<int> &ids, const QList<int> &closed_ids);
  void SetPlaylistUiPath(const int id, const QString &path);

  int CreatePlaylist(const QString &name, const QString &special_type);
  void SavePlaylistAsync(const int playlist_id, const PlaylistItemSaveDataList &items, const int last_played, PlaylistGeneratorPtr dynamic);
  void SavePlaylistItemsAsync(const int playlist_id, const PlaylistItemSaveDataList &items);
  void SavePlaylistLastPlayedAsync(const int playlist_id, const int last_played);
  void SavePlaylistSortAsync(const int playlist_id, const int sort_column, const Qt::SortOrder sort_order);
  void RenamePlaylist(const int id, const QString &new_name);
  void FavoritePlaylist(const int id, bool is_favorite);
  void RemovePlaylist(const int id);
  // Removes the playlist after the saves which are queued before it, so a queued save of the playlist doesn't run after it's removed.
  void RemovePlaylistAsync(const int id);
  // Emits PlaylistSaved() after the saves which are queued before it are done.
  void NotifyPlaylistSavedAsync(const int id, const quint64 sequence);

 public Q_SLOTS:
  void Exit();
  void SavePlaylist(const int playlist_id, const PlaylistItemSaveDataList &items, const int last_played, PlaylistGeneratorPtr dynamic);
  void SavePlaylistItems(const int playlist_id, const PlaylistItemSaveDataList &items);
  void SavePlaylistLastPlayed(const int playlist_id, const int last_played);
  void SavePlaylistSort(const int playlist_id, const int sort_column, const Qt::SortOrder sort_order);

 Q_SIGNALS:
  void ExitFinished();
  void PlaylistSaved(const int id, const quint64 sequence);

 private:
  bool CheckTransactionStarted(const ScopedTransaction &transaction);
  void CommitTransaction(ScopedTransaction &transaction);

  struct NewSongFromQueryState {
    QHash<QString, SongList> cached_cues_;
    QMutex mutex_;
  };

  static QString PlaylistItemsQuery();
  static PlaylistItemPtr NewPlaylistItemFromQuery(const SqlRow &row);
  PlaylistItemPtr RestoreCueData(PlaylistItemPtr item, SharedPtr<NewSongFromQueryState> state);
  // Closes the database connection of the current thread when it's a concurrent thread, since the connection is unique to the thread.
  void CloseInConcurrentThread();

  enum GetPlaylistsFlags {
    GetPlaylists_OpenInUi = 1,
    GetPlaylists_Favorite = 2,
    GetPlaylists_All = GetPlaylists_OpenInUi | GetPlaylists_Favorite
  };
  PlaylistList GetPlaylists(const GetPlaylistsFlags flags);

  const SharedPtr<Database> database_;
  const SharedPtr<TaggerClient> tagger_client_;
  const SharedPtr<CollectionBackend> collection_backend_;
  QThread *original_thread_;
};

#endif  // PLAYLISTBACKEND_H
