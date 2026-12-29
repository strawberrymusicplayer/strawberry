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

#ifndef PLAYLIST_H
#define PLAYLIST_H

#include "config.h"

#include <optional>
#include <functional>

#include <QtGlobal>
#include <QObject>
#include <QAbstractItemModel>
#include <QAbstractListModel>
#include <QPersistentModelIndex>
#include <QPointer>
#include <QFuture>
#include <QList>
#include <QMap>
#include <QSet>
#include <QHash>
#include <QMultiMap>
#include <QMultiHash>
#include <QMetaType>
#include <QVariant>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QUuid>
#include <QColor>
#include <QRgb>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "tagger/taggerclient.h"
#include "covermanager/albumcoverloaderresult.h"
#include "playlistitem.h"
#include "playlistsequence.h"
#include "smartplaylists/playlistgenerator_fwd.h"
#include <streaming/streamingservice.h>

class QMimeData;
class QUndoCommand;
class QUndoStack;
class QTimer;
class QThreadPool;

class TaskManager;
class UrlHandlers;
class CollectionBackend;
class PlaylistBackend;
class PlaylistFilter;
class Queue;
class PlaylistGeneratorInserter;
class RadioService;

namespace PlaylistUndoCommands {
class InsertItems;
class MoveItems;
class ReOrderItems;
class RemoveItems;
class ShuffleItems;
class SortItems;
}  // namespace PlaylistUndoCommands

using ColumnAlignmentMap = QMap<int, Qt::Alignment>;
Q_DECLARE_METATYPE(Qt::Alignment)
Q_DECLARE_METATYPE(ColumnAlignmentMap)

class Playlist : public QAbstractListModel {
  Q_OBJECT

  friend class PlaylistUndoCommandInsertItems;
  friend class PlaylistUndoCommandRemoveItems;
  friend class PlaylistUndoCommandMoveItems;
  friend class PlaylistUndoCommandReOrderItems;
  friend class PlaylistUndoCommandShuffleItems;
  friend class PlaylistUndoCommandSortItems;
  friend class PlaylistTest;

 public:
  explicit Playlist(const SharedPtr<TaskManager> task_manager,
                    const SharedPtr<UrlHandlers> url_handlers,
                    const SharedPtr<PlaylistBackend> playlist_backend,
                    const SharedPtr<CollectionBackend> collection_backend,
                    const SharedPtr<TaggerClient> tagger_client,
                    const int id,
                    const QString &special_type = QString(),
                    const bool favorite = false,
                    QObject *parent = nullptr);

  ~Playlist() override;

  // Reading files on a slow or unreachable network share can take long, so the files of the playlists are checked and read in a thread pool of their own, and the threads of the global thread pool, which restores and loads playlists, are not all waiting for the files.
  static QThreadPool *FileThreadPool();

  void SkipTracks(const QModelIndexList &source_indexes);

  // Always add new columns to the end of this enum - the values are persisted
  enum class Column {
    Title = 0,
    TitleSort,
    Artist,
    ArtistSort,
    Album,
    AlbumSort,
    AlbumArtist,
    AlbumArtistSort,
    Performer,
    PerformerSort,
    Composer,
    ComposerSort,
    Year,
    OriginalYear,
    Track,
    Disc,
    Length,
    Genre,
    Samplerate,
    Bitdepth,
    Bitrate,
    URL,
    BaseFilename,
    Filesize,
    Filetype,
    DateCreated,
    DateModified,
    PlayCount,
    SkipCount,
    LastPlayed,
    Comment,
    Grouping,
    Source,
    Moodbar,
    Rating,
    HasCUE,
    EBUR128IntegratedLoudness,
    EBUR128LoudnessRange,
    BPM,
    Mood,
    InitialKey,
    ColumnCount
  };
  using Columns = QList<Column>;
  static constexpr int ColumnCount = static_cast<int>(Column::ColumnCount);

  enum Role {
    Role_IsCurrent = Qt::UserRole + 1,
    Role_IsPaused,
    Role_StopAfter,
    Role_QueuePosition,
    Role_CanSetRating,
  };

  enum class AutoScroll {
    Never,
    Maybe,
    Always
  };

  static const char *kCddaMimeType;
  static const char *kRowsMimetype;
  static const char *kPlayNowMimetype;
  static const int kUndoStackSize;
  static const int kUndoItemLimit;

  static bool CompareItems(const Column column, const Qt::SortOrder sort_order, PlaylistItemPtr a, PlaylistItemPtr b);

  static QString column_name(const Column column);
  static QString abbreviated_column_name(const Column column);

  static bool column_is_editable(const Column column);
  static bool set_column_value(Song &song, Column column, const QVariant &value);

  // Persistence
  void ScheduleSave();
  // Saves only the metadata of the item, not the whole playlist.
  void ScheduleSaveItem(const PlaylistItemPtr &item);

  // Accessors
  PlaylistFilter *filter() const;
  Queue *queue() const { return queue_; }

  int id() const { return id_; }
  const QString &ui_path() const { return ui_path_; }
  void set_ui_path(const QString &path) { ui_path_ = path; }
  bool is_favorite() const { return favorite_; }
  // A closed favorite playlist is kept until it's saved, it's not used while it's closed, also not as the source of a drag.
  bool is_closed() const { return closed_; }
  void set_closed(const bool closed) { closed_ = closed; }
  bool has_pending_save() const;
  // True when there are changes which aren't saved, also when they wait for the playlist to be restored, then the save timer is not active.
  bool has_unsaved_changes() const;
  bool has_pending_inserts() const { return pending_inserts_ > 0; }
  // Incremented every time saving is queued to the playlist backend.
  quint64 save_generation() const { return save_generation_; }
  void set_favorite(const bool favorite) { favorite_ = favorite; }

  int current_row() const;
  int last_played_row() const;
  void reset_last_played();
  void reset_played_indexes() { played_indexes_.clear(); }
  int next_row(const bool ignore_repeat_track = false);
  int previous_row(const bool ignore_repeat_track = false) const;
  int take_previous_row(const bool ignore_repeat_track = false);

  QModelIndex current_index() const;

  bool stop_after_current() const;
  bool stop_after_playing_song() const;
  bool is_dynamic() const { return static_cast<bool>(dynamic_playlist_); }
  bool is_sorted() const { return is_sorted_; }
  Column sort_column() const { return sort_column_; }
  Qt::SortOrder sort_order() const { return sort_order_; }
  // True while the saved items are loaded, the playlist is not saved until they are inserted.
  bool is_restoring() const { return restoring_; }
  // True while the saved items are not in the playlist, since they are still loaded, or could not be read from the database.
  // It's false when the playlist was cleared, then the saved items won't be inserted.
  bool has_unrestored_items() const { return restore_failed_ || (restoring_ && !cancel_restore_); }
  int dynamic_history_length() const;
  // The number of items in a dynamic playlist which are left to play.
  int dynamic_future_length() const;
  // True while items are generated for the dynamic playlist, which are going to be inserted at the end.
  bool is_generating_dynamic_items() const { return dynamic_playlist_ && dynamic_items_pending_ > 0; }

  QString special_type() const { return special_type_; }
  void set_special_type(const QString &v) { special_type_ = v; }

  const PlaylistItemPtr &item_at(const int index) const { return items_[index]; }
  bool has_item_at(const int index) const { return index >= 0 && index < rowCount(); }

  // The item is looked up by its UUID, since it can have been replaced when it finished loading, see UpdateItems().
  int row_of(const PlaylistItemPtr &item) const { return IndexByUuId(item->uuid()); }

  PlaylistItemPtr current_item() const;
  QUuid current_uuid() const;

  PlaylistItem::Options current_item_options() const;
  Song current_item_metadata() const;

  PlaylistItemPtrList collection_items(const Song::Source source, const int song_id) const;

  // Updates the items which are only in the undo commands with the changed collection songs, these are not in collection_items().
  void UpdateCollectionSongsInUndoCommands(const SongList &songs);

  // Keeps the changed collection songs while the playlist is restoring, the items being restored are updated with them before they are inserted.
  void UpdateCollectionSongsWhileRestoring(const SongList &songs);

  const PlaylistItemPtr ItemByUuId(const QUuid &uuid) const;
  int IndexByUuId(const QUuid &uuid) const;

  SongList GetAllSongs() const;
  PlaylistItemPtrList GetAllItems() const;
  quint64 GetTotalLength() const;  // in seconds

  void set_sequence(PlaylistSequence *v);
  PlaylistSequence *sequence() const { return playlist_sequence_; }

  PlaylistSequence::ShuffleMode ShuffleMode() const { return playlist_sequence_ && !is_dynamic() ? playlist_sequence_->shuffle_mode() : PlaylistSequence::ShuffleMode::Off; }
  PlaylistSequence::RepeatMode RepeatMode() const { return playlist_sequence_ && !is_dynamic() ? playlist_sequence_->repeat_mode() : PlaylistSequence::RepeatMode::Off; }

  int HalfPlayingTimeS() const { return !is_dynamic() && playlist_sequence_ ? playlist_sequence_->half_playing_time_s() : 20; }
  int PercentInterestSong() const { return !is_dynamic() && playlist_sequence_ ? playlist_sequence_->percent_interest_song() : 0; }

  QUndoStack *undo_stack() const { return undo_stack_; }

  // Rows removed in several parts, like the ranges of a selection, are undone as one step, the parts are removed between these calls.
  void BeginRemoveItemsUndoStep(const int count);
  void EndRemoveItemsUndoStep();
  bool removeRows(const QList<int> &rows);

  bool scrobbled() const { return scrobbled_; }
  void set_scrobbled(const bool state) { scrobbled_ = state; }
  qint64 scrobble_point_nanosec() const { return scrobble_point_; }
  void UpdateScrobblePoint(const qint64 seek_point_nanosec = 0);
  void UpdateScrobblePoint(const qint64 seek_point_nanosec, const qint64 length_nanosec);
  void SetScrobbleState(const bool scrobbled, const qint64 scrobble_point_nanosec);

  // Changing the playlist
  void InsertItems(const PlaylistItemPtrList &itemsIn, const int pos = -1, const bool play_now = false, const bool enqueue = false, const bool enqueue_next = false);
  // Inserts copies of items which can already be in a playlist, so they are not shared, and loads the tags which were not loaded yet.
  void InsertItemCopies(const PlaylistItemPtrList &items, const int pos = -1, const bool play_now = false, const bool enqueue = false, const bool enqueue_next = false);
  void InsertCollectionItems(const SongList &songs, const int pos = -1, const bool play_now = false, const bool enqueue = false, const bool enqueue_next = false, const bool signal = false);
  void InsertSongs(const SongList &songs, const int pos = -1, const bool play_now = false, const bool enqueue = false, const bool enqueue_next = false, const bool signal = false);
  QList<QUuid> InsertSongsOrCollectionItems(const SongList &songs, const QString &playlist_name = QString(), const int pos = -1, const bool play_now = false, const bool enqueue = false, const bool enqueue_next = false, const bool signal = false);
  void InsertSmartPlaylist(PlaylistGeneratorPtr gen, const int pos = -1, const bool play_now = false, const bool enqueue = false, const bool enqueue_next = false, const bool signal = false);
  void InsertStreamingItems(StreamingServicePtr service, const SongList &songs, const int pos = -1, const bool play_now = false, const bool enqueue = false, const bool enqueue_next = false, const bool signal = false);
  void InsertRadioItems(const SongList &songs, const int pos = -1, const bool play_now = false, const bool enqueue = false, const bool enqueue_next = false, const bool signal = false);

  void ReshuffleIndices();

  // If this playlist contains the current item, this method will apply the "valid" flag on it.
  // If the "valid" flag is false, the song will be greyed out. Otherwise, the grey color will be undone.
  // If the song is a local file, and it's valid but non-existent or invalid but exists, the
  // song will be reloaded to even out the situation because obviously something has changed.
  // This returns true if this playlist had current item when the method was invoked.
  bool ApplyValidityOnCurrentSong(const QUrl &url, bool valid);

  // Removes from the playlist all local files that don't exist anymore.
  void RemoveDeletedSongs();

  void StopAfter(const int row);
  void SetStopAfterPlayingSong(const bool stop_after);
  void ReloadItems(const QList<int> &rows);
  void InformOfCurrentSongChange(const bool minor);

  // Just emits the dataChanged() signal so the mood column is repainted.
#ifdef HAVE_MOODBAR
  void MoodbarUpdated(const QModelIndex &idx);
#endif

  // QAbstractListModel
  int rowCount(const QModelIndex &parent = QModelIndex()) const override { Q_UNUSED(parent) return static_cast<int>(items_.count()); }
  int columnCount(const QModelIndex &parent = QModelIndex()) const override { Q_UNUSED(parent) return static_cast<int>(ColumnCount); }
  QVariant data(const QModelIndex &idx, const int role = Qt::DisplayRole) const override;
  bool setData(const QModelIndex &idx, const QVariant &value, const int role) override;
  QVariant headerData(const int section, const Qt::Orientation orientation, const int role = Qt::DisplayRole) const override;
  Qt::ItemFlags flags(const QModelIndex &idx) const override;
  QStringList mimeTypes() const override;
  Qt::DropActions supportedDropActions() const override;
  QMimeData *mimeData(const QModelIndexList &indexes) const override;
  bool dropMimeData(const QMimeData *data, Qt::DropAction action, const int row, const int column, const QModelIndex &parent_index) override;

  // Inserts the data in this playlist, which was just created for it, so it's renamed if the data is a playlist file with a name.
  bool DropMimeDataInNewPlaylist(const QMimeData *data, const Qt::DropAction action);

  // Returns true if the data are rows dragged from this playlist.
  bool IsDraggedFromThisPlaylist(const QMimeData *data) const;
  void sort(const int sort_column_number, const Qt::SortOrder sort_order) override;
  bool removeRows(const int row, const int count, const QModelIndex &parent = QModelIndex()) override;
  bool RemoveItemWithSignal(PlaylistItemPtr item);

  static Columns ChangedColumns(const Song &metadata1, const Song &metadata2);
  static bool MinorMetadataChange(const Song &old_metadata, const Song &new_metadata);
  static bool IsSameCollectionSong(const Song &old_song, const Song &new_song);
  bool UpdateItemMetadata(PlaylistItemPtr item, const Song &new_metadata, const bool stream_metadata_update);
  bool UpdateItemMetadata(const int row, PlaylistItemPtr item, const Song &new_metadata, const bool stream_metadata_update);
  void RowDataChanged(const int row, const Columns &columns);

  // Changes rating of a song to the given value asynchronously
  void RateSong(const QModelIndex &idx, const float rating);
  void RateSongs(const QModelIndexList &index_list, const float rating);

  // True if the metadata of the items is used when they are inserted, to sort the playlist or to shuffle the albums or groupings.
  bool insert_uses_metadata() const;
  void set_auto_sort(const bool auto_sort) { auto_sort_ = auto_sort; }

  void ReloadItem(const QPersistentModelIndex &idx, PlaylistItemPtr item, const bool saved = false, const quint64 save_generation = -1, const Song &fallback_metadata = Song());

  // Writes the value of the column to the file of the song in the row, like when renumbering tracks.
  // The other tags are read from the file when writing, so tags changed in the file since the song was added to the playlist are not overwritten.
  // Returns false when the song is not a local file, or the value can't be set for the column.
  bool SaveColumnValue(const QModelIndex &idx, const Column column, const QVariant &value);

  // Saves the changes waiting for the save timer now, used when exiting, since the timer would fire after the playlist backend exited.
  // Changes made while restoring are saved when the playlist is restored, wait for RestoreDone() when is_restoring() is true.
  // This starts restoring the playlist again when it failed before, so is_restoring() can be true after this.
  void SavePending();

  // Stops reading files when exiting, also the CUE sheets of a playlist being restored, unless it has unsaved changes, which are saved with the restored items.
  void CancelFileTasks();

 public Q_SLOTS:
  void set_current_row(const int i, const Playlist::AutoScroll autoscroll = Playlist::AutoScroll::Maybe, const bool is_stopping = false, const bool force_inform = false);
  void Paused();
  void Playing();
  void Stopped();
  void IgnoreSorting(const bool value) { ignore_sorting_ = value; }

  void ClearStreamMetadata();
  void UpdateItems(SongList songs, const QSet<QUuid> &uuids = QSet<QUuid>());

  void Clear();
  void RemoveDuplicateSongs();
  void RemoveUnavailableSongs();
  void Shuffle();

  void ShuffleModeChanged(const PlaylistSequence::ShuffleMode shuffle_mode);

  void SetColumnAlignment(const ColumnAlignmentMap &alignment);

  // If new_playlist is set, the playlist was just created for the URLs, and is renamed if they have a playlist file with a name.
  void InsertUrls(const QList<QUrl> &urls, const int pos = -1, const bool play_now = false, const bool enqueue = false, const bool enqueue_next = false, const bool signal = false, const bool new_playlist = false);
  // Removes items with given indices from the playlist. This operation is not undoable.
  void RemoveItemsWithoutUndo(const QList<int> &indicesIn);

  void ExpandDynamicPlaylist();
  void RepopulateDynamicPlaylist();
  void TurnOffDynamicPlaylist();

  void AlbumCoverLoaded(const Song &song, const AlbumCoverLoaderResult &result);

 Q_SIGNALS:
  void PendingInsertsCancelled();
  void PendingInsertsFinished();
  void FileTasksCancelled();
  // Emitted when items were generated for the dynamic playlist, before they are inserted, or when generating them was cancelled.
  void DynamicItemsGenerated();
  void RestoreFinished();
  // Emitted when restoring finished or was cancelled.
  void RestoreDone();
  void CurrentSongChanged(const Song &metadata);
  void CurrentSongMetadataChanged(const Song &metadata);
  void CurrentItemReplaced(PlaylistItemPtr old_item, PlaylistItemPtr new_item);
  void EditingFinished(const int playlist_id, const QModelIndex idx, const QVariant &value);
  void PlayRequested(const QModelIndex idx, const Playlist::AutoScroll autoscroll);
  void MaybeAutoscroll(const Playlist::AutoScroll autoscroll);

  // Signals that the underlying list of items was changed, meaning that something was added to it, removed from it or the ordering changed.
  void PlaylistChanged();
  void DynamicModeChanged(bool dynamic);

  // Emitted when undoing or redoing a column sort changes which column (if any) is sorted, so the header's sort indicator can be kept in sync without triggering another sort.
  void SortStateChanged(const bool is_sorted, const Playlist::Column column, const Qt::SortOrder sort_order);

  void Error(QString message);

  // Signals that the queue has changed, meaning that the remaining queued items should update their position.
  void QueueChanged();

  void PlaylistItemsAdded(const int playlist_id, const QList<QUuid> &track_ids, const QUuid after_track_id);
  void PlaylistItemsRemoved(const int playlist_id, const QList<QUuid> &track_ids);
  void PlaylistItemMetadataChanged(const int playlist_id, const QUuid track_id);

  void Rename(const int id, const QString &name);

  // Emitted instead of inserting a dynamic smart playlist in a normal playlist with songs, it should be inserted in a new playlist.
  void NewDynamicPlaylistRequested(const QString &name, PlaylistGeneratorPtr generator, const bool play_now, const bool enqueue, const bool enqueue_next);

 private:
  bool InsertMimeData(const QMimeData *data, const Qt::DropAction action, const int row, const bool new_playlist);

  void Restore();
  void StartRestore();

  void SetCurrentIsPaused(const bool paused);
  // True when playback is stopped, and there is a last played item to continue from, not when the current item was removed while it was playing.
  bool is_stopped_at_last_played() const { return !current_item_index_.isValid() && removed_current_item_uuid_.isNull() && last_played_item_index_.isValid(); }
  // True when playback was stopped before the last played item, so that item wasn't played yet, and is the next one to play.
  bool is_stopped_before_last_played() const { return is_stopped_at_last_played() && stopped_before_item_index_ == last_played_item_index_; }
  // True when there is a current item, a last played item to continue from, or the current item was removed, false when nothing was played.
  bool has_play_position_item() const { return current_item_index_.isValid() || is_stopped_at_last_played() || !removed_current_item_uuid_.isNull(); }
  // The position in the play order which the next and previous items are relative to.
  int play_position() const;
  // The song which the next and previous songs on the same album are found with.
  Song play_position_metadata() const;
  int NextVirtualIndex(int i, const bool ignore_repeat_track) const;
  int PreviousVirtualIndex(int i, const bool ignore_repeat_track) const;
  bool FilterContainsVirtualIndex(const int i) const;

  template<typename T>
  void InsertSongItems(const SongList &songs, const int pos, const bool play_now, const bool enqueue, const bool enqueue_next = false, const bool signal = false);

  // Inserts the items through the undo stack, and auto-sorts afterwards if enabled, so that undo and redo replay the insert and the sort in the right order.
  void InsertItemsWithUndo(const PlaylistItemPtrList &items, const int requested_pos, const bool enqueue = false, const bool enqueue_next = false);

  // Modify the playlist without changing the undo stack.  These are used by our friends in PlaylistUndoCommands
  void InsertItemsWithoutUndo(const PlaylistItemPtrList &items, const int pos, const bool enqueue = false, const bool enqueue_next = false);
  PlaylistItemPtrList RemoveItemsWithoutUndo(const int row, const int count);
  PlaylistItemPtrList RemoveRowsWithoutUndo(const QList<int> &rows);
  void InsertRowsWithoutUndo(const QList<int> &rows, const PlaylistItemPtrList &items);
  void MergeShuffledVirtualItems(QList<int> new_rows);
  void ReshuffleIndicesAfterInsert();
  void RestorePositionOfRemovedCurrentItem(const QList<int> &inserted_rows);
  void RestoreRemovedLastPlayedItem(const QList<int> &inserted_rows);
  void ClearUndoStackAfterRemoval();
  // Returns the undo commands, including the commands in macros, an auto-sorted insert is a macro with the insert and sort commands as its children.
  QList<QUndoCommand*> UndoCommands() const;
  // Returns the items of an insert or remove command, these can be taken out of the playlist.
  static PlaylistItemPtrList UndoCommandItems(const QUndoCommand *undo_command);
  // Updates an item which is not in the playlist, if its collection song is one of the songs.
  static void UpdateCollectionItem(const PlaylistItemPtr &item, const QHash<int, Song> &songs_by_id);
  // Maps each item to its first row, like PlaylistItemPtrList::indexOf(), for looking up the rows of many items without scanning the list for each item.
  static QHash<const PlaylistItem*, int> FirstRowsOfItems(const PlaylistItemPtrList &items);
  // Returns true if the rows, in ascending order, are moved to where they already are.
  bool RowsStayInPlace(const QList<int> &source_rows, const int pos) const;
  void MoveItemsWithoutUndo(const QList<int> &source_rows, int pos);
  void MoveItemWithoutUndo(const int source, const int dest);
  void MoveItemsWithoutUndo(int start, const QList<int> &dest_rows);
  void MoveItemsToRows(const QList<int> &new_rows);
  void ReOrderWithoutUndo(const PlaylistItemPtrList &new_items);
  // Used by the sort undo command.
  void SetSortState(const bool is_sorted, const Column sort_column, const Qt::SortOrder sort_order);
  void DropPendingSort();

  // Returns the rows of the item in ascending order, using item_rows_.
  QList<int> ItemRows(const PlaylistItem *item) const;
  // Must be called whenever items_ is changed.
  void InvalidateItemRows();

  void RemoveItemsNotInQueue();

  void TurnOnDynamicPlaylist(PlaylistGeneratorPtr gen);
  void ResetDynamicItemsPending();
  PlaylistGeneratorInserter *NewDynamicInserter(const int count);
  void AddPendingInsert(QObject *inserter);
  void InsertDynamicItems(const int count);
  // Fills the future of a dynamic playlist again when all the items left to play were removed, or moved to the history.
  void FillEmptyDynamicFuture(const int old_future_length);

  // Grays out the songs whose file is missing, and "ungreys" and reloads the songs whose file is back.
  void InvalidateDeletedSongs();
  // Checks in another thread which local files of the songs are missing, and calls the function with the checked and the missing file names in the GUI thread.
  QFuture<QSet<QString>> CheckLocalFiles(const std::function<void(const QSet<QString> &filenames, const QSet<QString> &missing_filenames)> &finished);

  void ClearCollectionItems();

  // Shows the edited song, and writes the edited value to the file, see SaveColumnValue().
  // EditingFinished() is emitted for an edit in the playlist, not when the values are set from elsewhere.
  void SaveItem(const QModelIndex &idx, PlaylistItemPtr item, const Column column, const QVariant &value, const Song &song, const Song &pre_edit_metadata, const bool editing_finished);

  // Loads the metadata of the items in the playlist which only have the filename, since their playlist was closed, or they were copied, before it was loaded.
  void LoadMissingMetadata(const PlaylistItemPtrList &items);

 private Q_SLOTS:
  void TracksAboutToBeDequeued(const int begin);
  void TracksDequeued();
  void TracksEnqueued(const QModelIndex &parent_idx, const int begin, const int end);
  void QueueLayoutChanged();
  void SaveItemComplete(TaggerReplyPtr reply, const QPersistentModelIndex &idx, PlaylistItemPtr item, const quint64 save_generation, const Song &pre_edit_metadata);
  void ReloadItemComplete(const QPersistentModelIndex &idx, PlaylistItemPtr item, const Song &new_metadata, const quint64 save_generation, const Song &fallback_metadata, const bool saved);
  void ItemsLoaded(const std::optional<PlaylistItemPtrList> &loaded_items);
  void ForceScheduleSave();
  void ScheduleSaveLastPlayed();
  void Save();

 private:
  QList<int> QueuedRows(const int begin) const;
  void UpdateQueuePositions(QList<int> rows);

 private:
  bool is_loading_;
  PlaylistFilter *filter_;
  Queue *queue_;
  QTimer *timer_save_;

  QList<int> dequeue_changed_rows_;

  const SharedPtr<TaskManager> task_manager_;
  const SharedPtr<UrlHandlers> url_handlers_;
  const SharedPtr<PlaylistBackend> playlist_backend_;
  const SharedPtr<CollectionBackend> collection_backend_;
  const SharedPtr<TaggerClient> tagger_client_;

  int id_;
  QString ui_path_;
  bool favorite_;

  PlaylistItemPtrList items_;

  // The rows of the items in items_, rebuilt when needed after items_ changed, so finding the rows of an item doesn't scan the whole playlist.
  mutable QMultiHash<const PlaylistItem*, int> item_rows_;
  mutable bool item_rows_valid_;

  // Maps each item's UUID to the item, for fast lookups by UUID.
  // Only updated when items are added or removed; moves and reorders leave it untouched.
  QMap<QUuid, PlaylistItemPtr> items_by_uuid_;

  // What the pending timer_save_ has to write. save_all_ means the whole playlist is rewritten (rows added, removed or reordered, or last played/dynamic state changed);
  // otherwise only the rows in save_item_uuids_ are updated in place.
  bool save_all_;
  bool save_last_played_;
  QSet<QUuid> save_item_uuids_;

  // Contains the indices into items_ in the order that they will be played.
  QList<int> virtual_items_;

  QList<QPersistentModelIndex> played_indexes_;

  QPersistentModelIndex previous_item_index_;

  QMultiMap<int, PlaylistItemPtr> collection_items_[Song::kSourceCount];

  QPersistentModelIndex current_item_index_;
  QPersistentModelIndex last_played_item_index_;
  // The item which was set as the current item to play next time when playback stopped after the item before it.
  QPersistentModelIndex stopped_before_item_index_;
  QPersistentModelIndex stop_after_;
  bool stop_after_playing_song_;
  bool current_is_paused_;
  int current_virtual_index_;

  // Metadata of the current item if it was removed from the playlist, used to find the next track on the same album.
  Song removed_current_item_metadata_;

  // UUID of the current item if it was removed from the playlist, used to find its position when the removal is undone.
  QUuid removed_current_item_uuid_;

  // UUIDs of the last played items which were removed from the playlist since the last song was played, used to find the last played item when the removals are undone.
  // There can be several, since the history of a dynamic playlist ends at the item before a removed item, which can be removed too.
  QList<QUuid> removed_last_played_item_uuids_;

  PlaylistSequence *playlist_sequence_;

  // Hack to stop QTreeView::setModel sorting the playlist
  bool ignore_sorting_;

  QUndoStack *undo_stack_;
  int remove_items_undo_step_depth_;
  bool clear_undo_stack_;

  ColumnAlignmentMap column_alignments_;

  QString special_type_;

  // Cancel async restore if songs are already replaced
  bool restoring_;
  bool cancel_restore_;
  // The saved items could not be read from the database, the playlist is not saved until they are, since that would delete them.
  bool restore_failed_;
  // The restore was started again by saving, after it failed before, it's not tried again by itself when it fails too.
  bool restore_retry_;
  // A song was played, or the last played song was reset, before the saved items were restored, it's newer than the saved last played song.
  bool last_played_changed_before_restored_;

  QFuture<PlaylistItemPtrList> restore_cue_future_;

  // The sort to do when the saved items are restored, the column is -1 to stop treating the playlist as sorted.
  struct PendingSort {
    int column;
    Qt::SortOrder order;
  };
  std::optional<PendingSort> pending_sort_;

  // The collection songs changed while restoring, by ID.
  QHash<int, Song> songs_changed_while_restoring_;

  bool scrobbled_;
  qint64 scrobble_point_;

  PlaylistGeneratorPtr dynamic_playlist_;
  // The number of dynamic playlist items which are being generated, but not inserted yet.
  // Only items for the current dynamic playlist are counted, the generation changes when the dynamic playlist is turned on or off, so items requested before are not counted.
  int dynamic_items_pending_;
  // The number of pending items which are not being generated yet, since only one batch is generated at a time.
  int dynamic_items_queued_;
  int pending_inserts_;
  bool file_tasks_cancelled_;
  quint64 dynamic_generation_;
  QPointer<PlaylistGeneratorInserter> dynamic_inserter_;

  bool auto_sort_;
  bool is_sorted_;
  Column sort_column_;
  Qt::SortOrder sort_order_;
  // The sort state was changed, so the saved sort state is not restored.
  bool sort_state_changed_;
  bool closed_;
  quint64 save_generation_;
};

#endif  // PLAYLIST_H
