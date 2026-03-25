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

// This default value keep the current behavior : the duplicates are ignored
static constexpr bool REMOVE_DUPLICATES_DEFAULT = false;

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
                    const bool remove_duplicates = false,
                    QObject *parent = nullptr);

  ~Playlist() override;

  static QThreadPool *FileThreadPool();

  void SkipTracks(const QModelIndexList &source_indexes);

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

  void ScheduleSave();
  void ScheduleSaveItem(const PlaylistItemPtr &item);

  PlaylistFilter *filter() const;
  Queue *queue() const { return queue_; }

  int id() const { return id_; }
  const QString &ui_path() const { return ui_path_; }
  void set_ui_path(const QString &path) { ui_path_ = path; }
  bool is_favorite() const { return favorite_; }
  bool is_closed() const { return closed_; }
  void set_closed(const bool closed) { closed_ = closed; }
  bool has_pending_save() const;
  bool has_unsaved_changes() const;
  bool has_pending_inserts() const { return pending_inserts_ > 0; }
  quint64 save_generation() const { return save_generation_; }
  void set_favorite(const bool favorite) { favorite_ = favorite; }

  int current_row() const;
  int last_played_row() const;
  void reset_last_played();
  void reset_played_indexes() { played_indexes_.clear(); }
  int next_row(const bool ignore_repeat_track = false);
  int previous_row(const bool ignore_repeat_track = false) const;
  int take_previous_row(const bool ignore_repeat_track = false);

  void update_setting(const bool remove_duplicates) {
    remove_duplicates_ = remove_duplicates;
  }

  QModelIndex current_index() const;

  bool stop_after_current() const;
  bool stop_after_playing_song() const;
  bool is_dynamic() const { return static_cast<bool>(dynamic_playlist_); }
  bool is_sorted() const { return is_sorted_; }
  Column sort_column() const { return sort_column_; }
  Qt::SortOrder sort_order() const { return sort_order_; }
  bool is_restoring() const { return restoring_; }
  bool has_unrestored_items() const { return restore_failed_ || (restoring_ && !cancel_restore_); }
  int dynamic_history_length() const;
  int dynamic_future_length() const;
  bool is_generating_dynamic_items() const { return dynamic_playlist_ && dynamic_items_pending_ > 0; }

  QString special_type() const { return special_type_; }
  void set_special_type(const QString &v) { special_type_ = v; }

  const PlaylistItemPtr &item_at(const int index) const { return items_[index]; }
  bool has_item_at(const int index) const { return index >= 0 && index < rowCount(); }

  int row_of(const PlaylistItemPtr &item) const { return IndexByUuId(item->uuid()); }

  PlaylistItemPtr current_item() const;
  QUuid current_uuid() const;

  PlaylistItem::Options current_item_options() const;
  Song current_item_metadata() const;

  PlaylistItemPtrList collection_items(const Song::Source source, const int song_id) const;

  void UpdateCollectionSongsInUndoCommands(const SongList &songs);

  void UpdateCollectionSongsWhileRestoring(const SongList &songs);

  const PlaylistItemPtr ItemByUuId(const QUuid &uuid) const;
  int IndexByUuId(const QUuid &uuid) const;

  SongList GetAllSongs() const;
  PlaylistItemPtrList GetAllItems() const;
  quint64 GetTotalLength() const;

  void set_sequence(PlaylistSequence *v);
  PlaylistSequence *sequence() const { return playlist_sequence_; }

  PlaylistSequence::ShuffleMode ShuffleMode() const { return playlist_sequence_ && !is_dynamic() ? playlist_sequence_->shuffle_mode() : PlaylistSequence::ShuffleMode::Off; }
  PlaylistSequence::RepeatMode RepeatMode() const { return playlist_sequence_ && !is_dynamic() ? playlist_sequence_->repeat_mode() : PlaylistSequence::RepeatMode::Off; }

  int HalfPlayingTimeS() const { return !is_dynamic() && playlist_sequence_ ? playlist_sequence_->half_playing_time_s() : 20; }
  int PercentInterestSong() const { return !is_dynamic() && playlist_sequence_ ? playlist_sequence_->percent_interest_song() : 0; }

  QUndoStack *undo_stack() const { return undo_stack_; }

  void BeginRemoveItemsUndoStep(const int count);
  void EndRemoveItemsUndoStep();
  bool removeRows(const QList<int> &rows);

  bool scrobbled() const { return scrobbled_; }
  void set_scrobbled(const bool state) { scrobbled_ = state; }
  qint64 scrobble_point_nanosec() const { return scrobble_point_; }
  void UpdateScrobblePoint(const qint64 seek_point_nanosec = 0);
  void UpdateScrobblePoint(const qint64 seek_point_nanosec, const qint64 length_nanosec);
  void SetScrobbleState(const bool scrobbled, const qint64 scrobble_point_nanosec);

  void InsertItems(const PlaylistItemPtrList &itemsIn, const int pos = -1, const bool play_now = false, const bool enqueue = false, const bool enqueue_next = false);
  void InsertItemCopies(const PlaylistItemPtrList &items, const int pos = -1, const bool play_now = false, const bool enqueue = false, const bool enqueue_next = false);
  void InsertCollectionItems(const SongList &songs, const int pos = -1, const bool play_now = false, const bool enqueue = false, const bool enqueue_next = false, const bool signal = false);
  void InsertSongs(const SongList &songs, const int pos = -1, const bool play_now = false, const bool enqueue = false, const bool enqueue_next = false, const bool signal = false);
  QList<QUuid> InsertSongsOrCollectionItems(const SongList &songs, const QString &playlist_name = QString(), const int pos = -1, const bool play_now = false, const bool enqueue = false, const bool enqueue_next = false, const bool signal = false);
  void InsertSmartPlaylist(PlaylistGeneratorPtr gen, const int pos = -1, const bool play_now = false, const bool enqueue = false, const bool enqueue_next = false, const bool signal = false);
  void InsertStreamingItems(StreamingServicePtr service, const SongList &songs, const int pos = -1, const bool play_now = false, const bool enqueue = false, const bool enqueue_next = false, const bool signal = false);
  void InsertRadioItems(const SongList &songs, const int pos = -1, const bool play_now = false, const bool enqueue = false, const bool enqueue_next = false, const bool signal = false);

  void ReshuffleIndices();

  bool ApplyValidityOnCurrentSong(const QUrl &url, bool valid);

  // Get the real position for skipping the grouped tracks
  int get_real_pos(int pos, const int origin);

  // Update the list of the tracks moved
  void update_list_to_move(QList<int> &list);

  void RemoveDeletedSongs();

  void StopAfter(const int row);
  void SetStopAfterPlayingSong(const bool stop_after);
  void ReloadItems(const QList<int> &rows);
  void InformOfCurrentSongChange(const bool minor);

#ifdef HAVE_MOODBAR
  void MoodbarUpdated(const QModelIndex &idx);
#endif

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

  bool DropMimeDataInNewPlaylist(const QMimeData *data, const Qt::DropAction action);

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

  void RateSong(const QModelIndex &idx, const float rating);
  void RateSongs(const QModelIndexList &index_list, const float rating);

  bool insert_uses_metadata() const;
  void set_auto_sort(const bool auto_sort) { auto_sort_ = auto_sort; }

  void ReloadItem(const QPersistentModelIndex &idx, PlaylistItemPtr item, const bool saved = false, const quint64 save_generation = -1, const Song &fallback_metadata = Song());

  bool SaveColumnValue(const QModelIndex &idx, const Column column, const QVariant &value);

  void SavePending();

  void CancelFileTasks();

  void RemoveDuplicateSongs(PlaylistItemPtrList &items);

 public Q_SLOTS:
  void set_current_row(const int i, const Playlist::AutoScroll autoscroll = Playlist::AutoScroll::Maybe, const bool is_stopping = false, const bool force_inform = false);
  void Paused();
  void Playing();
  void Stopped();
  void IgnoreSorting(const bool value) { ignore_sorting_ = value; }

  void ClearStreamMetadata();
  void UpdateItems(SongList songs, const QSet<QUuid> &uuids = QSet<QUuid>());

  void Clear();
  void RemoveDuplicateSongs() {
    RemoveDuplicateSongs(items_);
  }
  bool removeRows(QList<int> &rows) {
    return removeRows(rows, items_);
  }

  void RemoveUnavailableSongs();
  void Shuffle();

  void ShuffleModeChanged(const PlaylistSequence::ShuffleMode shuffle_mode);

  void SetColumnAlignment(const ColumnAlignmentMap &alignment);

  void InsertUrls(const QList<QUrl> &urls, const int pos = -1, const bool play_now = false, const bool enqueue = false, const bool enqueue_next = false, const bool signal = false, const bool new_playlist = false);
  void RemoveItemsWithoutUndo(const QList<int> &indicesIn);

  void ExpandDynamicPlaylist();
  void RepopulateDynamicPlaylist();
  void TurnOffDynamicPlaylist();

  void AlbumCoverLoaded(const Song &song, const AlbumCoverLoaderResult &result);

 Q_SIGNALS:
  void PendingInsertsCancelled();
  void PendingInsertsFinished();
  void FileTasksCancelled();
  void DynamicItemsGenerated();
  void RestoreFinished();
  void RestoreDone();
  void CurrentSongChanged(const Song &metadata);
  void CurrentSongMetadataChanged(const Song &metadata);
  void CurrentItemReplaced(PlaylistItemPtr old_item, PlaylistItemPtr new_item);
  void EditingFinished(const int playlist_id, const QModelIndex idx, const QVariant &value);
  void PlayRequested(const QModelIndex idx, const Playlist::AutoScroll autoscroll);
  void MaybeAutoscroll(const Playlist::AutoScroll autoscroll);

  void PlaylistChanged();
  void DynamicModeChanged(bool dynamic);

  void SortStateChanged(const bool is_sorted, const Playlist::Column column, const Qt::SortOrder sort_order);

  void Error(QString message);

  void QueueChanged();
  void PlayableItemsChanged();

  void PlaylistItemsAdded(const int playlist_id, const QList<QUuid> &track_ids, const QUuid after_track_id);
  void PlaylistItemsRemoved(const int playlist_id, const QList<QUuid> &track_ids);
  void PlaylistItemMetadataChanged(const int playlist_id, const QUuid track_id);

  void Rename(const int id, const QString &name);

  void NewDynamicPlaylistRequested(const QString &name, PlaylistGeneratorPtr generator, const bool play_now, const bool enqueue, const bool enqueue_next);

 private:
  bool InsertMimeData(const QMimeData *data, const Qt::DropAction action, const int row, const bool new_playlist);

  void Restore();
  void StartRestore();

  void SetCurrentIsPaused(const bool paused);
  bool is_stopped_at_last_played() const { return !current_item_index_.isValid() && removed_current_item_uuid_.isNull() && last_played_item_index_.isValid(); }
  bool is_stopped_before_last_played() const { return is_stopped_at_last_played() && stopped_before_item_index_ == last_played_item_index_; }
  bool has_play_position_item() const { return current_item_index_.isValid() || is_stopped_at_last_played() || !removed_current_item_uuid_.isNull(); }
  int play_position() const;
  Song play_position_metadata() const;
  int NextVirtualIndex(int i, const bool ignore_repeat_track) const;
  int PreviousVirtualIndex(int i, const bool ignore_repeat_track) const;
  bool FilterContainsVirtualIndex(const int i) const;

  template<typename T>
  void InsertSongItems(const SongList &songs, const int pos, const bool play_now, const bool enqueue, const bool enqueue_next = false, const bool signal = false);

  void InsertItemsWithUndo(const PlaylistItemPtrList &items, const int requested_pos, const bool enqueue = false, const bool enqueue_next = false);

  void InsertItemsWithoutUndo(const PlaylistItemPtrList &items, const int pos, const bool enqueue = false, const bool enqueue_next = false);
  PlaylistItemPtrList RemoveItemsWithoutUndo(const int row, const int count);
  PlaylistItemPtrList RemoveRowsWithoutUndo(const QList<int> &rows, PlaylistItemPtrList &items);
  void InsertRowsWithoutUndo(const QList<int> &rows, PlaylistItemPtrList &items);
  void MergeShuffledVirtualItems(QList<int> new_rows);
  void ReshuffleIndicesAfterInsert();
  void RestorePositionOfRemovedCurrentItem(const QList<int> &inserted_rows);
  void RestoreRemovedLastPlayedItem(const QList<int> &inserted_rows);
  void ClearUndoStackAfterRemoval();
  QList<QUndoCommand*> UndoCommands() const;
  static PlaylistItemPtrList UndoCommandItems(const QUndoCommand *undo_command);
  static void UpdateCollectionItem(const PlaylistItemPtr &item, const QHash<int, Song> &songs_by_id);
  static QHash<const PlaylistItem*, int> FirstRowsOfItems(const PlaylistItemPtrList &items);
  bool RowsStayInPlace(const QList<int> &source_rows, const int pos) const;
  void MoveItemsWithoutUndo(const QList<int> &source_rows, int pos);
  void MoveItemWithoutUndo(const int source, const int dest);
  void MoveItemsWithoutUndo(int start, const QList<int> &dest_rows);
  void MoveItemsToRows(const QList<int> &new_rows);
  void ReOrderWithoutUndo(const PlaylistItemPtrList &new_items);
  void SetSortState(const bool is_sorted, const Column sort_column, const Qt::SortOrder sort_order);
  void DropPendingSort();

  QList<int> ItemRows(const PlaylistItem *item) const;
  void InvalidateItemRows();

  void RemoveItemsNotInQueue();

  // Removes rows with given indices from this playlist.
  bool removeRows(const QList<int> &rows, PlaylistItemPtrList &items);
  void TurnOnDynamicPlaylist(PlaylistGeneratorPtr gen);
  void ResetDynamicItemsPending();
  PlaylistGeneratorInserter *NewDynamicInserter(const int count);
  void AddPendingInsert(QObject *inserter);
  void InsertDynamicItems(const int count);
  void FillEmptyDynamicFuture(const int old_future_length);

  void InvalidateDeletedSongs();
  QFuture<QSet<QString>> CheckLocalFiles(const std::function<void(const QSet<QString> &filenames, const QSet<QString> &missing_filenames)> &finished);

  void ClearCollectionItems();

  void SaveItem(const QModelIndex &idx, PlaylistItemPtr item, const Column column, const QVariant &value, const Song &song, const Song &pre_edit_metadata, const bool editing_finished);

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

  mutable QMultiHash<const PlaylistItem*, int> item_rows_;
  mutable bool item_rows_valid_;

  QMap<QUuid, PlaylistItemPtr> items_by_uuid_;

  bool save_all_;
  bool save_last_played_;
  QSet<QUuid> save_item_uuids_;

  QList<int> virtual_items_;

  QList<QPersistentModelIndex> played_indexes_;

  QPersistentModelIndex previous_item_index_;

  QMultiMap<int, PlaylistItemPtr> collection_items_[Song::kSourceCount];

  QPersistentModelIndex current_item_index_;
  QPersistentModelIndex last_played_item_index_;
  QPersistentModelIndex stopped_before_item_index_;
  QPersistentModelIndex stop_after_;
  bool stop_after_playing_song_;
  bool current_is_paused_;
  int current_virtual_index_;

  Song removed_current_item_metadata_;

  QUuid removed_current_item_uuid_;

  QList<QUuid> removed_last_played_item_uuids_;

  PlaylistSequence *playlist_sequence_;

  bool ignore_sorting_;

  QUndoStack *undo_stack_;
  int remove_items_undo_step_depth_;
  bool clear_undo_stack_;

  ColumnAlignmentMap column_alignments_;

  QString special_type_;

  bool restoring_;
  bool cancel_restore_;
  bool restore_failed_;
  bool restore_retry_;
  bool last_played_changed_before_restored_;

  QFuture<PlaylistItemPtrList> restore_cue_future_;

  struct PendingSort {
    int column;
    Qt::SortOrder order;
  };
  std::optional<PendingSort> pending_sort_;

  QHash<int, Song> songs_changed_while_restoring_;

  bool scrobbled_;
  qint64 scrobble_point_;

  PlaylistGeneratorPtr dynamic_playlist_;
  int dynamic_items_pending_;
  int dynamic_items_queued_;
  int pending_inserts_;
  bool file_tasks_cancelled_;
  quint64 dynamic_generation_;
  QPointer<PlaylistGeneratorInserter> dynamic_inserter_;

  bool auto_sort_;
  bool is_sorted_;
  Column sort_column_;
  Qt::SortOrder sort_order_;
  bool sort_state_changed_;

  // Variables to insert tracks
  bool remove_duplicates_;

  bool closed_;
  quint64 save_generation_;
};

#endif  // PLAYLIST_H
