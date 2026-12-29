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

  // Returns the collection of playlists managed by this PlaylistManager.
  QList<Playlist*> GetAllPlaylists() const override;
  // Removes all deleted songs from all playlists.
  void RemoveDeletedSongs() override;
  // Returns true if the playlist is open
  bool IsPlaylistOpen(const int id);

  QItemSelection selection(const int id) const override;
  QItemSelection current_selection() const override { return selection(current_id()); }
  QItemSelection active_selection() const override { return selection(active_id()); }
  // The index which was current in the view when the playlist was shown the last time, or an invalid index.
  QModelIndex view_index(const int id) const;

  QString GetPlaylistName(const int index) const override { return playlists_[index].name; }
  bool IsPlaylistFavorite(const int index) const { return playlists_[index].p->is_favorite(); }

  void Init(PlaylistSequence *sequence, PlaylistContainer *playlist_container);

  SharedPtr<CollectionBackend> collection_backend() const override { return collection_backend_; }
  SharedPtr<PlaylistBackend> playlist_backend() const override { return playlist_backend_; }
  PlaylistSequence *sequence() const override { return sequence_; }
  PlaylistParser *parser() const override { return parser_; }
  PlaylistContainer *playlist_container() const override { return playlist_container_; }

  // Saves the changes of the playlists waiting to be saved, before the playlist backend exits.
  // Playlists still being restored are saved when they are restored, PendingPlaylistsSaved() is emitted when all playlists are saved, and the playlists being saved to files are written.
  void SavePendingPlaylistsAsync();

  // Calls the function with all the songs of the playlist, also when it's closed, still restoring, or could not be restored, then the saved songs are read from the database first.
  // The function is called directly when the playlist is restored, and with success set to false when the songs could not be read.
  void LoadSongs(const int id, const std::function<void(const bool success, const SongList &songs)> &finished);

  static QList<QPersistentModelIndex> SourceIndexes(Playlist *playlist, const QModelIndexList &proxy_indexes);
  static Playlist *PlaylistOfIndex(const QPersistentModelIndex &idx);

 public Q_SLOTS:
  bool New(const QString &name, const SongList &songs = SongList(), const QString &special_type = QString()) override;
  void Load(const QString &filename) override;
  void Save(const int id, const QString &playlist_name, const QString &filename, const PlaylistSettings::PathType path_type) override;
  // Display a file dialog to let user choose a file before saving the file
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
  // Makes the playlist of the index active, the index is either from the playlist or from its filter.
  // Returns the row in the playlist, or -1 when the index is not from an open playlist, then the active playlist is not changed.
  int SetActiveToPlaylistOfIndex(const QModelIndex &idx);

  void SelectionChanged(const QItemSelection &selection) override;

  // Makes a playlist current if it's open already, or opens it and makes it current if it is hidden.
  void SetCurrentOrOpen(const int id);

  // Convenience slots that defer to either current() or active()
  void ClearCurrent() override;
  void ShuffleCurrent() override;
  void RemoveDuplicatesCurrent() override;
  void RemoveUnavailableCurrent() override;

  void SongChangeRequestProcessed(const QUrl &url, const bool valid) override;

  void InsertUrls(const int id, const QList<QUrl> &urls, const int pos = -1, const bool play_now = false, const bool enqueue = false, const bool signal = false);
  void InsertSongs(const int id, const SongList &songs, const int pos = -1, const bool play_now = false, const bool enqueue = false, const bool signal = false);
  // Removes items with given indices from the playlist. This operation is not undoable.
  void RemoveItemsWithoutUndo(const int id, const QList<int> &indices);
  // Remove the current playing song
  void RemoveCurrentSong() const;

  void PlaySmartPlaylist(PlaylistGeneratorPtr generator, const bool as_new, const bool clear) override;

  // Rate current song using 0.0 - 1.0 scale.
  void RateCurrentSong(const float rating) override;
  // Rate current song using 0 - 5 scale.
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
  void UpdateSummaryText();
  void UpdateCollectionSongs(const SongList &songs);
  void PlaylistLoadingFinished(Playlist *playlist);
  void ClosedPlaylistSaved(const int id, const quint64 sequence);
  void NewDynamicPlaylist(const QString &name, PlaylistGeneratorPtr generator, const bool play_now, const bool enqueue, const bool enqueue_next);

 private:
  Playlist *AddPlaylist(const int id, const QString &name, const QString &special_type, const QString &ui_path, const bool favorite);
  // Closes the playlist, and removes it when delete_playlist is true or it's not a favorite, otherwise its pending changes are saved.
  bool ClosePlaylist(const int id, const bool delete_playlist);
  // Connects the playlist to the playlist manager, and adds it to the open playlists.
  void RegisterPlaylist(Playlist *playlist, const int id, const QString &name, const bool favorite);
  // Disconnects the connections made by RegisterPlaylist(), the other connections, like saving the pending changes when exiting, are kept.
  void UnregisterPlaylist(Playlist *playlist);
  // Keeps a closed favorite playlist until its pending changes are saved, after it's restored when it's still restoring.
  void KeepClosedPlaylistUntilSaved(const int id, Playlist *playlist);
  void SaveClosedPlaylist(const int id, Playlist *playlist);
  // Deletes the kept closed playlist without saving it, when it's removed.
  void DeleteClosedPlaylist(const int id);
  // Shows the file dialog for saving a playlist, and returns the file name, or an empty string if it was cancelled.
  QString GetSaveFileName(const QString &filename, const QString &filters, QString &selected_filter) const;
  // Makes exiting wait until the playlist is restored and its pending changes are saved, or until it's deleted.
  void WaitForRestoreAndSave(Playlist *playlist);
  void SavePendingWhenRestored(Playlist *playlist);
  void PendingPlaylistSaved(Playlist *playlist);
  void FileSaveFinished();
  // Saves the changes made while waiting, and emits PendingPlaylistsSaved() when exiting and nothing is left to wait for.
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

  // key = id
  QMap<int, Data> playlists_;

  // Playlists being restored when saving the pending changes when exiting.
  QSet<Playlist*> playlists_restoring_;

  // Playlists being restored at startup, AllPlaylistsLoaded() is emitted when they are all done.
  QSet<Playlist*> playlists_loading_;

  int current_;
  int active_;

  bool auto_sort_;

  // Closed favorite playlists, kept until their pending changes are saved, they are used again when they are opened before that.
  struct ClosedPlaylist {
    Playlist *playlist;
    // The sequence of the save notification, 0 while the playlist is restoring.
    quint64 save_sequence;
    // The save generation of the playlist when the save notification was queued.
    quint64 save_generation;
    // The connection saving the playlist when it's restored, or when the songs still being loaded are added, disconnected when it's opened again or removed before that.
    QMetaObject::Connection wait_connection;
  };
  QMap<int, ClosedPlaylist> closed_playlists_;
  quint64 save_sequence_;

  // All the playlists which have been open since startup, also when they are closed now.
  QSet<int> opened_playlist_ids_;

  // The number of playlists being saved to files which are waiting for their songs to be read.
  int pending_file_saves_;
  // Set when exiting, until PendingPlaylistsSaved() is emitted.
  bool saving_pending_playlists_;
};

#endif  // PLAYLISTMANAGER_H
