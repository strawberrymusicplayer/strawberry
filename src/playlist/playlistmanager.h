/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2018-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef PLAYLISTMANAGER_H
#define PLAYLISTMANAGER_H

#include "config.h"

#include <functional>

#include <QtGlobal>
#include <QObject>
#include <QPersistentModelIndex>
#include <QItemSelectionModel>
#include <QList>
#include <QModelIndex>
#include <QMap>
#include <QSet>
#include <QString>
#include <QUrl>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "constants/playlistsettings.h"
#include "playlistmanagerinterface.h"
#include "playlist.h"
#include "smartplaylists/playlistgenerator.h"

class TaskManager;
class TaggerClient;
class UrlHandlers;
class CollectionBackend;
class CurrentAlbumCoverLoader;
class PlaylistBackend;
class PlaylistContainer;
class PlaylistParser;
class PlaylistSequence;

class PlaylistManager : public PlaylistManagerInterface {
  Q_OBJECT

 public:
  explicit PlaylistManager(const SharedPtr<TaskManager> task_manager,
                           const SharedPtr<TaggerClient> tagger_client,
                           const SharedPtr<UrlHandlers> url_handlers,
                           const SharedPtr<PlaylistBackend> playlist_backend,
                           const SharedPtr<CollectionBackend> collection_backend,
                           const SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader,
                           QObject *parent = nullptr);

  ~PlaylistManager() override;

  void ReloadSettings();

  int current_id() const override { return current_; }
  int active_id() const override { return active_; }

  QList<int> playlist_ids() const override { return playlists_.keys(); }
  QString playlist_name(const int id) const override { return playlists_[id].name; }
  Playlist *playlist(const int id) const override { return playlists_[id].p; }
  Playlist *current() const override { return playlist(current_id()); }
  Playlist *active() const override { return playlist(active_id()); }

  QList<Playlist*> GetAllPlaylists() const override;
  void RemoveDeletedSongs() override;
  bool IsPlaylistOpen(const int id);

  QItemSelection selection(const int id) const override;
  QItemSelection current_selection() const override { return selection(current_id()); }
  QItemSelection active_selection() const override { return selection(active_id()); }
  QModelIndex view_index(const int id) const;

  QString GetPlaylistName(const int index) const override { return playlists_[index].name; }
  bool IsPlaylistFavorite(const int index) const { return playlists_[index].p->is_favorite(); }

  void Init(PlaylistSequence *sequence, PlaylistContainer *playlist_container);

  SharedPtr<CollectionBackend> collection_backend() const override { return collection_backend_; }
  SharedPtr<PlaylistBackend> playlist_backend() const override { return playlist_backend_; }
  PlaylistSequence *sequence() const override { return sequence_; }
  PlaylistParser *parser() const override { return parser_; }
  PlaylistContainer *playlist_container() const override { return playlist_container_; }

  void ShuffleCurrent(const PlaylistSequence::ShuffleMode shuffle_mode) override;

  // Saves the changes of the playlists waiting to be saved, before the playlist backend exits.
  // Playlists still being restored are saved when they are restored, PendingPlaylistsSaved() is emitted when all playlists are saved, and the playlists being saved to files are written.
  void SavePendingPlaylistsAsync();

  void LoadSongs(const int id, const std::function<void(const bool success, const SongList &songs)> &finished);

  static QList<QPersistentModelIndex> SourceIndexes(Playlist *playlist, const QModelIndexList &proxy_indexes);
  static Playlist *PlaylistOfIndex(const QPersistentModelIndex &idx);

  void UpdateCurrentItemMetadata(const PlaylistItemPtr &current_item, const Song &song);
  void ClearStreamMetadata(const PlaylistItemPtr &item);

 public Q_SLOTS:
  bool New(const QString &name, const SongList &songs = SongList(), const QString &special_type = QString()) override;
  void Load(const QString &filename) override;
  void Save(const int id, const QString &playlist_name, const QString &filename, const PlaylistSettings::PathType path_type) override;
  void SaveWithUI(const int id, const QString &playlist_name);
  void Rename(const int id, const QString &new_name) override;
  void Favorite(const int id, bool favorite);
  void Delete(const int id) override;
  bool Close(const int id) override;
  void Open(const int id) override;
  void ChangePlaylistOrder(const QList<int> &ids) override;

  void SetCurrentPlaylist(const int id) override;
  void SetActivePlaylist(const int id) override;
  void SetActiveToCurrent() override;
  int SetActiveToPlaylistOfIndex(const QModelIndex &idx);

  void SelectionChanged(const QItemSelection &selection) override;

  void SetCurrentOrOpen(const int id);

  void ClearCurrent() override;
  // TODO : this method is only used for external unit tests : the version with parameter is the one that is used.
  void ShuffleCurrent() override;
  void RemoveDuplicatesCurrent() override;
  void RemoveUnavailableCurrent() override;

  void SongChangeRequestProcessed(const QUrl &url, const bool valid) override;

  void InsertUrls(const int id, const QList<QUrl> &urls, const int pos = -1, const bool play_now = false, const bool enqueue = false, const bool signal = false);
  void InsertSongs(const int id, const SongList &songs, const int pos = -1, const bool play_now = false, const bool enqueue = false, const bool signal = false);
  void RemoveItemsWithoutUndo(const int id, const QList<int> &indices);
  void RemoveCurrentSong() const;

  void PlaySmartPlaylist(PlaylistGeneratorPtr generator, const bool as_new, const bool clear) override;

  void RateCurrentSong(const float rating) override;
  void RateCurrentSong2(const int rating) override;

  void SaveAllPlaylists();

  void SetActivePlaying() override;
  void SetActivePaused() override;
  void SetActiveStopped() override;

 Q_SIGNALS:
  void PendingPlaylistsSaved();

 private Q_SLOTS:
  void OneOfPlaylistsChanged();
  void OneOfPlaylistsQueueChanged();
  void OneOfPlaylistsPlayableItemsChanged();
  void OneOfPlaylistsDynamicModeChanged();
  void UpdateSummaryText();
  void UpdateCollectionSongs(const SongList &songs);
  void PlaylistLoadingFinished(Playlist *playlist);
  void ClosedPlaylistSaved(const int id, const quint64 sequence);
  void NewDynamicPlaylist(const QString &name, PlaylistGeneratorPtr generator, const bool play_now, const bool enqueue, const bool enqueue_next);

 private:
  Playlist *AddPlaylist(const int id, const QString &name, const QString &special_type, const QString &ui_path, const bool favorite);
  bool ClosePlaylist(const int id, const bool delete_playlist);
  void RegisterPlaylist(Playlist *playlist, const int id, const QString &name, const bool favorite);
  void UnregisterPlaylist(Playlist *playlist);
  void KeepClosedPlaylistUntilSaved(const int id, Playlist *playlist);
  void SaveClosedPlaylist(const int id, Playlist *playlist);
  void DeleteClosedPlaylist(const int id);
  QString GetSaveFileName(const QString &filename, const QString &filters, QString &selected_filter) const;
  void WaitForRestoreAndSave(Playlist *playlist);
  void SavePendingWhenRestored(Playlist *playlist);
  void PendingPlaylistSaved(Playlist *playlist);
  void FileSaveFinished();
  void CheckPendingPlaylistsSaved();

 private:
  struct Data {
    explicit Data(Playlist *_p = nullptr, const QString &_name = QString()) : p(_p), name(_name), scroll_position(-1) {}
    Playlist *p;
    QString name;
    QList<QPersistentModelIndex> selected_rows;
    QPersistentModelIndex view_index;
    int scroll_position;
  };

  const SharedPtr<TaskManager> task_manager_;
  const SharedPtr<TaggerClient> tagger_client_;
  const SharedPtr<UrlHandlers> url_handlers_;
  const SharedPtr<PlaylistBackend> playlist_backend_;
  const SharedPtr<CollectionBackend> collection_backend_;
  const SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader_;
  PlaylistSequence *sequence_;
  PlaylistParser *parser_;
  PlaylistContainer *playlist_container_;

  QMap<int, Data> playlists_;

  QSet<Playlist*> playlists_restoring_;

  QSet<Playlist*> playlists_loading_;

  int current_;
  int active_;

  bool auto_sort_;

  struct ClosedPlaylist {
    Playlist *playlist;
    quint64 save_sequence;
    quint64 save_generation;
    QMetaObject::Connection wait_connection;
  };
  QMap<int, ClosedPlaylist> closed_playlists_;
  quint64 save_sequence_;

  QSet<int> opened_playlist_ids_;

  int pending_file_saves_;
  bool saving_pending_playlists_;
};

#endif  // PLAYLISTMANAGER_H
