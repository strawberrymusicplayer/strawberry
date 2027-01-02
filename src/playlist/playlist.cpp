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

#include "config.h"

#include <cstdlib>
#include <algorithm>
#include <iterator>
#include <utility>
#include <memory>
#include <optional>
#include <functional>
#include <unordered_map>
#include <random>
#include <chrono>

#include <QObject>
#include <QtConcurrentRun>
#include <QFuture>
#include <QFutureWatcher>
#include <QPromise>
#include <QIODevice>
#include <QDataStream>
#include <QBuffer>
#include <QFile>
#include <QList>
#include <QMap>
#include <QHash>
#include <QSet>
#include <QMimeData>
#include <QVariant>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QFont>
#include <QBrush>
#include <QUndoStack>
#include <QUndoCommand>
#include <QAbstractListModel>
#include <QMutableListIterator>
#include <QFlags>
#include <QTimer>
#include <QThreadPool>
#include <QPointer>
#include <QCoreApplication>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/mimedata.h"
#include "core/song.h"
#include "core/songmimedata.h"
#include "settings/settings.h"
#include "constants/timeconstants.h"
#include "constants/playlistsettings.h"
#include "tagger/taggerclient.h"
#include "collection/collectionmanager.h"
#include "collection/collectionbackend.h"
#include "collection/collectionplaylistitem.h"
#include "covermanager/albumcoverloaderresult.h"
#include "queue/queue.h"
#include "playlist.h"
#include "playlistitem.h"
#include "playlistitemsavedata.h"
#include "playlistview.h"
#include "playlistsequence.h"
#include "playlistbackend.h"
#include "playlistfilter.h"
#include "playlistitemmimedata.h"
#include "playlistrowsmimedata.h"
#include "songloaderinserter.h"
#include "songplaylistitem.h"
#include "playlistundocommandinsertitems.h"
#include "playlistundocommandremoveitems.h"
#include "playlistundocommandmoveitems.h"
#include "playlistundocommandreorderitems.h"
#include "playlistundocommandsortitems.h"
#include "playlistundocommandshuffleitems.h"

#include "smartplaylists/playlistgenerator.h"
#include "smartplaylists/playlistgeneratorinserter.h"
#include "smartplaylists/playlistgeneratormimedata.h"

#include "streaming/streamserviceplaylistitem.h"
#include "streaming/streamsongmimedata.h"
#include "streaming/streamingservice.h"

#include "radios/radiomimedata.h"
#include "radios/radiostreamplaylistitem.h"

using std::make_shared;
using namespace std::chrono_literals;
using namespace Qt::Literals::StringLiterals;

const char *Playlist::kCddaMimeType = "x-content/audio-cdda";
const char *Playlist::kRowsMimetype = "application/x-strawberry-playlist-rows";
const char *Playlist::kPlayNowMimetype = "application/x-strawberry-play-now";
const int Playlist::kUndoStackSize = 20;
const int Playlist::kUndoItemLimit = 500;

namespace {

constexpr int kInvalidSongPriority = 200;
constexpr QRgb kInvalidSongColor = qRgb(0xC0, 0xC0, 0xC0);

constexpr int kDynamicHistoryPriority = 100;
constexpr QRgb kDynamicHistoryColor = qRgb(0x80, 0x80, 0x80);

constexpr qint64 kMinScrobblePointNsecs = 31LL * kNsecPerSec;
constexpr qint64 kMaxScrobblePointNsecs = 240LL * kNsecPerSec;

constexpr int kMaxPlayedIndexes = 100;

constexpr int kFileThreadCount = 4;

}  // namespace

Playlist::Playlist(const SharedPtr<TaskManager> task_manager,
                   const SharedPtr<UrlHandlers> url_handlers,
                   const SharedPtr<PlaylistBackend> playlist_backend,
                   const SharedPtr<CollectionBackend> collection_backend,
                   const SharedPtr<TaggerClient> tagger_client,
                   const int id,
                   const QString &special_type,
                   const bool favorite,
                   const int grouped_before_queue,
                   QObject *parent)
    : QAbstractListModel(parent),
      is_loading_(false),
      filter_(new PlaylistFilter(this)),
      queue_(new Queue(this, this)),
      timer_save_(new QTimer(this)),
      task_manager_(task_manager),
      url_handlers_(url_handlers),
      playlist_backend_(playlist_backend),
      collection_backend_(collection_backend),
      tagger_client_(tagger_client),
      id_(id),
      favorite_(favorite),
      item_rows_valid_(false),
      save_all_(false),
      save_last_played_(false),
      stop_after_playing_song_(false),
      current_is_paused_(false),
      current_virtual_index_(-1),
      playlist_sequence_(nullptr),
      ignore_sorting_(false),
      undo_stack_(new QUndoStack(this)),
      remove_items_undo_step_depth_(0),
      clear_undo_stack_(false),
      special_type_(special_type),
      restoring_(false),
      cancel_restore_(false),
      restore_failed_(false),
      restore_retry_(false),
      last_played_changed_before_restored_(false),
      scrobbled_(false),
      scrobble_point_(-1),
      dynamic_items_pending_(0),
      dynamic_items_queued_(0),
      pending_inserts_(0),
      file_tasks_cancelled_(false),
      dynamic_generation_(0),
      auto_sort_(false),
      is_sorted_(false),
      sort_column_(Column::Title),
      sort_order_(Qt::AscendingOrder),
      sort_state_changed_(false),
      left_grouped_song_before_queue_(grouped_before_queue),
      init_grouped_song_before_queue_(grouped_before_queue),
      next_song_after_queued_(-1),
      closed_(false),
      save_generation_(0) {

  undo_stack_->setUndoLimit(kUndoStackSize);

  Restore();

  filter_->setSourceModel(this);
  QObject::connect(filter_, &PlaylistFilter::FilterStringChanged, this, &Playlist::PlayableItemsChanged);
  queue_->setSourceModel(this);

  // Connected after the filter and the queue, so they handled the inserted or removed rows before the summary and others read the rows through them.
  QObject::connect(this, &Playlist::rowsInserted, this, &Playlist::PlaylistChanged);
  QObject::connect(this, &Playlist::rowsRemoved, this, &Playlist::PlaylistChanged);

  QObject::connect(queue_, &Queue::TracksAboutToBeRemoved, this, &Playlist::TracksAboutToBeDequeued);
  QObject::connect(queue_, &Queue::TracksRemoved, this, &Playlist::TracksDequeued);

  QObject::connect(queue_, &Queue::rowsInserted, this, &Playlist::TracksEnqueued);

  QObject::connect(queue_, &Queue::layoutChanged, this, &Playlist::QueueLayoutChanged);

  QObject::connect(timer_save_, &QTimer::timeout, this, &Playlist::Save);

  column_alignments_ = PlaylistView::DefaultColumnAlignment();

  timer_save_->setSingleShot(true);
  timer_save_->setInterval(900ms);

}

Playlist::~Playlist() {
  items_.clear();
  ClearCollectionItems();
}

template<typename T>
void Playlist::InsertSongItems(const SongList &songs, const int pos, const bool play_now, const bool enqueue, const bool enqueue_next, const bool signal) {

  PlaylistItemPtrList items;
  items.reserve(songs.count());
  for (const Song &song : songs) {
    items << make_shared<T>(song, signal);
  }

  InsertItems(items, pos, play_now, enqueue, enqueue_next);

}

QVariant Playlist::headerData(const int section, Qt::Orientation orientation, const int role) const {

  Q_UNUSED(orientation)

  if (role != Qt::DisplayRole && role != Qt::ToolTipRole) return QVariant();

  const QString name = column_name(static_cast<Playlist::Column>(section));
  if (!name.isEmpty()) return name;

  return QVariant();

}

bool Playlist::column_is_editable(const Playlist::Column column) {

  switch (column) {
    case Column::Title:
    case Column::TitleSort:
    case Column::Artist:
    case Column::ArtistSort:
    case Column::Album:
    case Column::AlbumSort:
    case Column::AlbumArtist:
    case Column::AlbumArtistSort:
    case Column::Composer:
    case Column::ComposerSort:
    case Column::Performer:
    case Column::PerformerSort:
    case Column::Grouping:
    case Column::Track:
    case Column::Disc:
    case Column::Year:
    case Column::Genre:
    case Column::Comment:
      return true;
    default:
      break;
  }

  return false;

}

bool Playlist::set_column_value(Song &song, const Playlist::Column column, const QVariant &value) {

  if (!song.IsEditable()) return false;

  switch (column) {
    case Column::Title:
      song.set_title(value.toString());
      break;
    case Column::TitleSort:
      song.set_titlesort(value.toString());
      break;
    case Column::Artist:
      song.set_artist(value.toString());
      break;
    case Column::ArtistSort:
      song.set_artistsort(value.toString());
      break;
    case Column::Album:
      song.set_album(value.toString());
      break;
    case Column::AlbumSort:
      song.set_albumsort(value.toString());
      break;
    case Column::AlbumArtist:
      song.set_albumartist(value.toString());
      break;
    case Column::AlbumArtistSort:
      song.set_albumartistsort(value.toString());
      break;
    case Column::Composer:
      song.set_composer(value.toString());
      break;
    case Column::ComposerSort:
      song.set_composersort(value.toString());
      break;
    case Column::Performer:
      song.set_performer(value.toString());
      break;
    case Column::PerformerSort:
      song.set_performersort(value.toString());
      break;
    case Column::Grouping:
      song.set_grouping(value.toString());
      break;
    case Column::Track:
      song.set_track(value.toInt());
      break;
    case Column::Disc:
      song.set_disc(value.toInt());
      break;
    case Column::Year:
      song.set_year(value.toInt());
      break;
    case Column::Genre:
      song.set_genre(value.toString());
      break;
    case Column::Comment:
      song.set_comment(value.toString());
      break;
    default:
      break;
  }

  return true;

}

QVariant Playlist::data(const QModelIndex &idx, const int role) const {

  if (!idx.isValid()) {
    return QVariant();
  }

  switch (role) {
    case Role_IsCurrent:
      return current_item_index_.isValid() && idx.row() == current_item_index_.row();

    case Role_IsPaused:
      return current_is_paused_;

    case Role_StopAfter:
      return stop_after_.isValid() && stop_after_.row() == idx.row();

    case Role_QueuePosition:
      return queue_->PositionOf(idx);

    case Role_CanSetRating:
      return static_cast<Column>(idx.column()) == Column::Rating && items_[idx.row()]->IsLocalCollectionItem() && items_[idx.row()]->EffectiveMetadata().id() != -1;

    case Qt::EditRole:
    case Qt::ToolTipRole:
    case Qt::DisplayRole:{
      const PlaylistItemPtr item = items_[idx.row()];
      const Song song = item->EffectiveMetadata();

      // Don't forget to change Playlist::CompareItems when adding new columns
      switch (static_cast<Column>(idx.column())) {
        case Column::Title:              return song.PrettyTitle();
        case Column::TitleSort:          return song.titlesort();
        case Column::Artist:             return song.artist();
        case Column::ArtistSort:         return song.artistsort();
        case Column::Album:              return song.album();
        case Column::AlbumSort:          return song.albumsort();
        case Column::Length:             return song.length_nanosec();
        case Column::Track:              return song.track();
        case Column::Disc:               return song.disc();
        case Column::Year:               return song.year();
        case Column::OriginalYear:       return song.effective_originalyear();
        case Column::Genre:              return song.genre();
        case Column::AlbumArtist:        return song.playlist_effective_albumartist();
        case Column::AlbumArtistSort:    return song.albumartistsort();
        case Column::Composer:           return song.composer();
        case Column::ComposerSort:       return song.composersort();
        case Column::Performer:          return song.performer();
        case Column::PerformerSort:      return song.performersort();
        case Column::Grouping:           return song.grouping();

        case Column::PlayCount:          return song.playcount();
        case Column::SkipCount:          return song.skipcount();
        case Column::LastPlayed:         return song.lastplayed();

        case Column::Samplerate:         return song.samplerate();
        case Column::Bitdepth:           return song.bitdepth();
        case Column::Bitrate:            return song.bitrate();

        case Column::URL:                return song.display_url();
        case Column::BaseFilename:       return song.basefilename();
        case Column::Filesize:           return song.filesize();
        case Column::Filetype:           return QVariant::fromValue(song.filetype());
        case Column::DateModified:       return song.mtime();
        case Column::DateCreated:        return song.ctime();

        case Column::Comment:
          if (role == Qt::DisplayRole)   return song.comment().simplified();
          return song.comment();

        case Column::EBUR128IntegratedLoudness: return song.ebur128_integrated_loudness_lufs().has_value() ? song.ebur128_integrated_loudness_lufs().value() : QVariant();

        case Column::EBUR128LoudnessRange:      return song.ebur128_loudness_range_lu().has_value() ? song.ebur128_loudness_range_lu().value() : QVariant();

        case Column::Source:             return QVariant::fromValue(song.source());

        case Column::Rating:             return song.rating();

        case Column::HasCUE:             return song.has_cue();

        case Column::BPM:                return song.bpm();
        case Column::Mood:               return song.mood();
        case Column::InitialKey:         return song.initial_key();

        case Column::Moodbar:
        case Column::ColumnCount:
          break;

      }

      return QVariant();
    }

    case Qt::TextAlignmentRole:
      return QVariant(column_alignments_.value(idx.column(), (Qt::AlignLeft | Qt::AlignVCenter)));

    case Qt::ForegroundRole:
      if (current_item_index_.isValid() && idx.row() == current_item_index_.row()) {
        // Ignore any custom colours for the currently playing item - they might clash with the glowing current track indicator.
        return QVariant();
      }

      if (items_[idx.row()]->HasCurrentForegroundColor()) {
        return QBrush(items_[idx.row()]->GetCurrentForegroundColor());
      }
      if (idx.row() < dynamic_history_length() - 1) {
        return QBrush(kDynamicHistoryColor);
      }

      return QVariant();

    case Qt::BackgroundRole:
      if (current_item_index_.isValid() && idx.row() == current_item_index_.row()) {
        // Ignore any custom colours for the currently playing item - they might clash with the glowing current track indicator.
        return QVariant();
      }

      if (items_[idx.row()]->HasCurrentBackgroundColor()) {
        return QBrush(items_[idx.row()]->GetCurrentBackgroundColor());
      }
      return QVariant();

    case Qt::FontRole:
      if (items_[idx.row()]->GetShouldSkip()) {
        QFont track_font;
        track_font.setStrikeOut(true);
        return track_font;
      }
      return QVariant();

    default:
      return QVariant();
  }

}

#ifdef HAVE_MOODBAR
// Just emits the dataChanged() signal so the mood column is repainted.
void Playlist::MoodbarUpdated(const QModelIndex &idx) {
  Q_EMIT dataChanged(idx.sibling(idx.row(), static_cast<int>(Column::Moodbar)), idx.sibling(idx.row(), static_cast<int>(Column::Moodbar)));
}
#endif

bool Playlist::setData(const QModelIndex &idx, const QVariant &value, const int role) {

  Q_UNUSED(role);

  const int row = idx.row();
  const PlaylistItemPtr item = item_at(row);
  const Song pre_edit_metadata = item->OriginalMetadata();
  Song song = pre_edit_metadata;

  // The edit role has the value of the editor, the display role shows comments on one line.
  if (idx.data(Qt::EditRole) == value) return false;

  if (!set_column_value(song, static_cast<Column>(idx.column()), value)) return false;

  if (song.url().isLocalFile()) {
    SaveItem(idx, item, static_cast<Column>(idx.column()), value, song, pre_edit_metadata, true);
  }
  else if (song.is_stream()) {
    if (item->HasStreamMetadata()) {
      // Updating the original metadata would replace the metadata of what is playing on the stream now, and the stream URL it resolved to, so only the edited value is changed in it too.
      Song stream_song = item->EffectiveMetadata();
      set_column_value(stream_song, static_cast<Column>(idx.column()), value);
      item->SetOriginalMetadata(song);
      UpdateItemMetadata(row, item, stream_song, true);
    }
    else {
      UpdateItemMetadata(row, item, song, false);
    }
    Q_EMIT EditingFinished(id_, idx, value);
    ScheduleSaveItem(item);
  }

  return true;

}

// Writes the value of the column to the file of the song in the row, like when renumbering tracks.
// The other tags are read from the file when writing, so tags changed in the file since the song was added to the playlist are not overwritten.
// Returns false when the song is not a local file, or the value can't be set for the column.
bool Playlist::SaveColumnValue(const QModelIndex &idx, const Column column, const QVariant &value) {

  const PlaylistItemPtr item = item_at(idx.row());
  if (!item) return false;

  const Song pre_edit_metadata = item->OriginalMetadata();
  if (!pre_edit_metadata.url().isLocalFile()) return false;

  Song song = pre_edit_metadata;
  if (!set_column_value(song, column, value)) return false;

  SaveItem(idx, item, column, value, song, pre_edit_metadata, false);

  return true;

}

// Shows the edited song, and writes the edited value to the file, see SaveColumnValue().
// EditingFinished() is emitted for an edit in the playlist, not when the values are set from elsewhere.
void Playlist::SaveItem(const QModelIndex &idx, PlaylistItemPtr item, const Column column, const QVariant &value, const Song &song, const Song &pre_edit_metadata, const bool editing_finished) {

  const int row = idx.row();

  // Show the edit immediately: otherwise the cell keeps displaying the pre-edit value (the view re-reads it right after the editor closes) until the write-then-reread round trip below completes asynchronously, which can take a perceptible moment and looks like the edit was reverted.
  UpdateItemMetadata(row, item, song, false);
  // Save the edit now, the playlist can be closed before the file is written and read again.
  ScheduleSaveItem(item);
  if (editing_finished) {
    Q_EMIT EditingFinished(id_, idx, value);
  }

  // Bump the item's save generation so a still-in-flight completion from an earlier edit to this same item can recognize (once it eventually completes) that it has been superseded, and avoid clobbering this newer edit with its own stale result.
  const quint64 save_generation = item->BumpSaveGeneration();

  // The song of the playlist can be older than the file, like when the tags were changed in the tag editor or another program, so only the edited value is written, the other tags are read from the file when writing.
  // The edits are written in order, each edit reads the file after the edits before it were written.
  TaggerReplyPtr reply = tagger_client_->UpdateFileAsync(song.url().toLocalFile(), [column, value](Song &file_song) { return set_column_value(file_song, column, value); });
  QPersistentModelIndex persistent_index = QPersistentModelIndex(idx);
  SharedPtr<QMetaObject::Connection> connection = make_shared<QMetaObject::Connection>();
  *connection = QObject::connect(&*reply, &TaggerReply::Finished, this, [this, reply, persistent_index, item, save_generation, pre_edit_metadata, connection]() {
    SaveItemComplete(reply, persistent_index, item, save_generation, pre_edit_metadata);
    QObject::disconnect(*connection);
  }, Qt::QueuedConnection);

}

void Playlist::SaveItemComplete(TaggerReplyPtr reply, const QPersistentModelIndex &idx, PlaylistItemPtr item, const quint64 save_generation, const Song &pre_edit_metadata) {

  // Each write only has the value of its own edit, so a failed write is reported also when the row was removed, or a newer edit superseded it.
  if (!reply->success()) {
    if (reply->error().isEmpty()) {
      Q_EMIT Error(tr("Could not write metadata to %1").arg(reply->filename()));
    }
    else {
      Q_EMIT Error(tr("Could not write metadata to %1: %2").arg(reply->filename(), reply->error()));
    }
  }

  if (!idx.isValid()) return;

  // A newer edit has already superseded this write (its own completion, still pending or already applied, is responsible for reconciling the item), so touching the item now would race it and could clobber the newer optimistic value with this stale write's outcome.
  // The newer edit reloads the song from the file when its write completed, so the value of this edit is not shown then.
  if (item->save_generation() != save_generation) return;

  if (!reply->success()) {
    // Resync with the actual file contents rather than assuming pre_edit_metadata still matches what's on disk: with consecutive edits to the same item, pre_edit_metadata is whatever the previous (optimistic) edit left in place, which can itself be a value that was never successfully written (e.g. its own write is still in flight, or already failed but was ignored here due to the generation guard above). Reading the file collapses any such chain of unconfirmed edits to the genuine on-disk state. Only if that reload itself fails to read the file do we fall back to pre_edit_metadata as a last resort.
    ReloadItem(idx, item, true, save_generation, pre_edit_metadata);
    return;
  }

  // Resync with the actual file contents: this confirms the value already shown optimistically by setData(), picking up any normalization the tag writer applied.
  ReloadItem(idx, item, true, save_generation, Song());

}

void Playlist::ReloadItem(const QPersistentModelIndex &idx, PlaylistItemPtr item, const bool saved, const quint64 save_generation, const Song &fallback_metadata) {

  // For a plain (non-save-triggered) reload the caller has no meaningful generation to hand in, so snapshot the item's current one here at kick-off time: if some other edit bumps it before this reload completes, ReloadItemComplete's staleness check below will then correctly detect that and discard this now-stale result instead of clobbering the newer edit.
  const quint64 current_save_generation = saved ? save_generation : item->save_generation();

  const Song original_song = item->OriginalMetadata();
  // The tags of the file are for the whole file, not for the track of the CUE sheet.
  if (!original_song.url().isLocalFile() || original_song.has_cue()) {
    ReloadItemComplete(idx, item, Song(), current_save_generation, fallback_metadata, saved);
    return;
  }

  TaggerReadFileReplyPtr reply = tagger_client_->ReadFileAsync(original_song.url().toLocalFile(), original_song);
  QObject::connect(&*reply, &TaggerReadFileReply::Finished, this, [this, idx, item, current_save_generation, fallback_metadata, saved](const QString &filename, const Song &song, const TaggerResult &result) {
    Song new_metadata;
    if (result.success()) {
      new_metadata = song;
    }
    else {
      qLog(Error) << "Could not reload file" << filename << result.error_string();
    }
    ReloadItemComplete(idx, item, new_metadata, current_save_generation, fallback_metadata, saved);
  }, Qt::QueuedConnection);

}

void Playlist::ReloadItemComplete(const QPersistentModelIndex &idx, PlaylistItemPtr item, const Song &new_metadata, const quint64 save_generation, const Song &fallback_metadata, const bool saved) {

  if (!idx.isValid()) {
    return;
  }

  // Another edit superseded this one while the reload was in flight: skip applying this now-stale result so it doesn't clobber the newer edit.
  if (item->save_generation() != save_generation) {
    return;
  }

  bool changed = false;
  if (new_metadata.is_valid()) {
    changed = UpdateItemMetadata(idx.row(), item, new_metadata, false);
  }
  else if (fallback_metadata.is_valid()) {
    // The reload itself failed to read the file (e.g. a transient I/O error): fall back to the best metadata we still have rather than leaving whatever optimistic value was showing beforehand, which in the write-failure path this fallback comes from is known to have never been written to disk.
    changed = UpdateItemMetadata(idx.row(), item, fallback_metadata, false);
  }

  // After an edit the item is always saved, the edited value was saved before the file was written.
  // A reload which didn't change anything, like a reload of a missing file, isn't saved, saving every item of a large playlist one by one is slow.
  if (changed || saved) {
    ScheduleSaveItem(item);
  }

}

int Playlist::current_row() const {
  return current_item_index_.isValid() ? current_item_index_.row() : -1;
}

QModelIndex Playlist::current_index() const {
  return current_item_index_;
}

int Playlist::last_played_row() const {
  return last_played_item_index_.isValid() ? last_played_item_index_.row() : -1;
}

void Playlist::reset_last_played() {

  // The history of a dynamic playlist ends at the last played item, without it, the played items are no longer history, and are moved after the next song played.
  // The end is also reached when the filter hides the rest of the items.
  if (dynamic_playlist_) return;

  removed_last_played_item_uuids_.clear();

  if (!last_played_item_index_.isValid()) return;

  last_played_item_index_ = QPersistentModelIndex();
  ScheduleSaveLastPlayed();

}

void Playlist::ShuffleModeChanged(const PlaylistSequence::ShuffleMode shuffle_mode) {
  Q_UNUSED(shuffle_mode)
  ReshuffleIndices();
}

bool Playlist::FilterContainsVirtualIndex(const int i) const {
  if (i < 0 || i >= virtual_items_.count()) return false;

  return filter_->filterAcceptsRow(virtual_items_[i], QModelIndex());
}

// True if the metadata of the items is used when they are inserted, to sort the playlist or to shuffle the albums or groupings.
bool Playlist::insert_uses_metadata() const {

  const PlaylistSequence::ShuffleMode shuffle_mode = ShuffleMode();
  return (auto_sort_ && is_sorted_) || shuffle_mode == PlaylistSequence::ShuffleMode::Albums || shuffle_mode == PlaylistSequence::ShuffleMode::Grouping;

}

// The position in the play order which the next and previous items are relative to.
int Playlist::play_position() const {

  return is_stopped_at_last_played() ? static_cast<int>(virtual_items_.indexOf(last_played_row())) : current_virtual_index_;

}

// The song which the next and previous songs on the same album are found with.
Song Playlist::play_position_metadata() const {

  if (current_item()) return current_item_metadata();
  if (is_stopped_at_last_played()) return item_at(last_played_row())->EffectiveMetadata();

  return removed_current_item_metadata_;

}

int Playlist::NextVirtualIndex(int i, const bool ignore_repeat_track) const {

  const PlaylistSequence::RepeatMode repeat_mode = RepeatMode();
  // When nothing was played there is no album to stay on, so the first item is next.
  const bool album_only = has_play_position_item() && (repeat_mode == PlaylistSequence::RepeatMode::Album || ShuffleMode() == PlaylistSequence::ShuffleMode::InsideAlbum);

  // This one's easy - if we have to repeat the current track then just return i
  // Without a current item, i is the position before the removed current item, so there is nothing to repeat.
  if (repeat_mode == PlaylistSequence::RepeatMode::Track && !ignore_repeat_track && current_item_index_.isValid()) {
    if (!FilterContainsVirtualIndex(i)) {
      return static_cast<int>(virtual_items_.count());  // It's not in the filter any more
    }
    return i;
  }

  // If we're not bothered about whether a song is on the same album then return the next virtual index, whatever it is.
  if (!album_only) {
    ++i;

    // Advance i until we find any track that is in the filter, skipping the selected to be skipped
    while (i < virtual_items_.count() && (!FilterContainsVirtualIndex(i) || item_at(virtual_items_[i])->GetShouldSkip())) {
      ++i;
    }
    return i;
  }

  // We need to advance i until we get something else on the same album
  const Song last_song = play_position_metadata();
  for (int j = i + 1; j < virtual_items_.count(); ++j) {
    if (item_at(virtual_items_[j])->GetShouldSkip()) {
      continue;
    }
    const Song this_song = item_at(virtual_items_[j])->EffectiveMetadata();
    if (((last_song.is_compilation() && this_song.is_compilation()) ||
         last_song.effective_albumartist() == this_song.effective_albumartist()) &&
        last_song.album() == this_song.album() &&
        FilterContainsVirtualIndex(j)) {
      return j;  // Found one
    }
  }

  // Couldn't find one - return past the end of the list
  return static_cast<int>(virtual_items_.count());

}

int Playlist::PreviousVirtualIndex(int i, const bool ignore_repeat_track) const {

  const PlaylistSequence::RepeatMode repeat_mode = RepeatMode();
  // When nothing was played there is no album to stay on, so the last item is previous when repeating.
  const bool album_only = has_play_position_item() && (repeat_mode == PlaylistSequence::RepeatMode::Album || ShuffleMode() == PlaylistSequence::ShuffleMode::InsideAlbum);

  // This one's easy - if we have to repeat the current track then just return i
  // Without a current item, i is the position before the removed current item, so there is nothing to repeat.
  if (repeat_mode == PlaylistSequence::RepeatMode::Track && !ignore_repeat_track && current_item_index_.isValid()) {
    if (!FilterContainsVirtualIndex(i)) return -1;
    return i;
  }

  // When the current item was removed, i is the position before it, so i itself is the first candidate.
  // When the removal was undone, i is the position of the removed current item itself.
  // Cap it at the last valid index, since i is past the end of the list when wrapping around.
  const bool position_is_current = current_item_index_.isValid() || is_stopped_at_last_played() || (!removed_current_item_uuid_.isNull() && i >= 0 && i < virtual_items_.count() && item_at(virtual_items_[i])->uuid() == removed_current_item_uuid_);
  const int first_candidate = std::min(position_is_current ? i - 1 : i, static_cast<int>(virtual_items_.count()) - 1);

  // If we're not bothered about whether a song is on the same album then return the previous virtual index, whatever it is.
  if (!album_only) {
    i = first_candidate;

    // Decrement i until we find any track that is in the filter
    while (i >= 0 && (!FilterContainsVirtualIndex(i) || item_at(virtual_items_[i])->GetShouldSkip())) --i;
    return i;
  }

  // We need to decrement i until we get something else on the same album
  const Song last_song = play_position_metadata();
  for (int j = first_candidate; j >= 0; --j) {
    if (item_at(virtual_items_[j])->GetShouldSkip()) {
      continue;
    }
    Song this_song = item_at(virtual_items_[j])->EffectiveMetadata();
    if (((last_song.is_compilation() && this_song.is_compilation()) || last_song.effective_albumartist() == this_song.effective_albumartist()) && last_song.album() == this_song.album() && FilterContainsVirtualIndex(j)) {
      return j;  // Found one
    }
  }

  // Couldn't find one - return before the start of the list
  return -1;

}

int Playlist::next_row(const bool ignore_repeat_track, const bool no_grouping_track_count) {

  // This item was already taken from the queue, so it's before the items which are still queued.
  if (is_stopped_before_last_played() && !item_at(last_played_row())->GetShouldSkip()) {
    return last_played_row();
  }

  int next_virtual_index = next_song_after_queued_;

  if (next_virtual_index < 0) {
    next_virtual_index = NextVirtualIndex(current_virtual_index_, ignore_repeat_track);
    switch (RepeatMode()) {
      default:

        // Compare with unsigned int to avoid to check if it is less than the count but positive
        if (   static_cast<unsigned int>(current_virtual_index_) < static_cast<unsigned int>(virtual_items_.count())
            && static_cast<unsigned int>(next_virtual_index) < static_cast<unsigned int>(virtual_items_.count())   ) {
           // The two indexes are in the virtual items array
           Song this_song = item_at(virtual_items_[current_virtual_index_])->EffectiveMetadata();
           Song next_song = item_at(virtual_items_[next_virtual_index])->EffectiveMetadata();

           if (   this_song.IsOnSameGrouping(next_song)
               && (   left_grouped_song_before_queue_ == 0
                   || no_grouping_track_count
                   || --left_grouped_song_before_queue_ > 0   )   ) {
              // We have two choices here :
              // either resetting left_grouped_song_before_queue_ as soon as there is no queued song,
              // that is too say, when a song will be queued, you will have to wait the setted number of grouped song before playing it
              // either resetting left_grouped_song_before_queue_ when it reaches 0,
              // that is too say, when a song will be queued, you will have to wait every n th grouped song before playing it
              if (queue_->is_empty())
              // if (left_grouped_song_before_queue_ == 0)
              {
                left_grouped_song_before_queue_ = init_grouped_song_before_queue_;
              }
              // The next song is on the same grouping than the current one,
              // it cannot be interrupt by the queued items
              break;
           }
        }

        [[fallthrough]];

      case PlaylistSequence::RepeatMode::Scan:
      case PlaylistSequence::RepeatMode::Track:

        // Reset the grouping values
        left_grouped_song_before_queue_ = init_grouped_song_before_queue_;

        // Any queued items take priority
        if (!queue_->is_empty()) {
          // Remember the location in the current playlist to go back right there after the queued play
          next_song_after_queued_ = next_virtual_index;

          // Play the queued song
          return queue_->PeekNext();
        }

        break;
    }
  }
  // Any queued items take priority
  else if (!queue_->is_empty()) {
    // We already remember the location where we want to go back after the queued play
    // we just have to return the next queued song
    return queue_->PeekNext();
  }
  else if (next_song_after_queued_ >= 0 && !no_grouping_track_count) {
     // No more queued song, go back to the list to play
     next_song_after_queued_ = -1;
  }

  const int position = play_position();
  if (next_virtual_index >= virtual_items_.count() && is_stopped_at_last_played() && ShuffleMode() != PlaylistSequence::ShuffleMode::Off) {
    // Playing again starts a new shuffle order, so the items before the last played item can be played too.
    next_virtual_index = NextVirtualIndex(-1, ignore_repeat_track);
    if (next_virtual_index == position) next_virtual_index = static_cast<int>(virtual_items_.count());
  }
  if (next_virtual_index >= virtual_items_.count()) {
    // We've gone off the end of the playlist.

    switch (RepeatMode()) {
      case PlaylistSequence::RepeatMode::Off:
      case PlaylistSequence::RepeatMode::Scan:
        return -1;
      case PlaylistSequence::RepeatMode::Track:
        // The current item was removed, so there is nothing to repeat.
        if (!current_item_index_.isValid() && !is_stopped_at_last_played()) return -1;
        next_virtual_index = position;
        break;

      default:
        ReshuffleIndices();
        // With shuffle, the current track is at the start of the new order, so continue after it.
        // This also makes calling next_row() again return the same row, instead of continuing from the current track's position in another order.
        next_virtual_index = static_cast<int>(virtual_items_.count());
        if (ShuffleMode() != PlaylistSequence::ShuffleMode::Off) {
          next_virtual_index = NextVirtualIndex(current_virtual_index_, ignore_repeat_track);
        }
        // Start from the beginning without shuffle, or if the current track is the only one to play.
        if (next_virtual_index >= virtual_items_.count()) {
          next_virtual_index = NextVirtualIndex(-1, ignore_repeat_track);
        }
        break;
    }
  }

  // Still off the end?  Then just give up
  if (next_virtual_index < 0 || next_virtual_index >= virtual_items_.count()) return -1;

  return virtual_items_.value(next_virtual_index);

}

int Playlist::previous_row(const bool ignore_repeat_track) const {

  for (qint64 i = played_indexes_.count() - 1; i >= 0; --i) {
    const QPersistentModelIndex &idx = played_indexes_.at(i);
    if (idx.isValid() && idx != current_item_index_) return idx.row();
  }

  const int position = play_position();
  int prev_virtual_index = PreviousVirtualIndex(position, ignore_repeat_track);
  if (prev_virtual_index < 0) {
    // We've gone off the beginning of the playlist.

    switch (RepeatMode()) {
      case PlaylistSequence::RepeatMode::Off:
        return -1;
      case PlaylistSequence::RepeatMode::Track:
        // The current item was removed, so there is nothing to repeat.
        if (!current_item_index_.isValid() && !is_stopped_at_last_played()) return -1;
        prev_virtual_index = position;
        break;

      default:
        prev_virtual_index = PreviousVirtualIndex(static_cast<int>(virtual_items_.count()), ignore_repeat_track);
        break;
    }
  }

  // Still off the beginning?  Then just give up
  if (prev_virtual_index < 0) return -1;

  return virtual_items_.value(prev_virtual_index);

}

int Playlist::take_previous_row(const bool ignore_repeat_track) {

  int row = -1;
  while (!played_indexes_.isEmpty()) {
    const QPersistentModelIndex idx = played_indexes_.takeLast();
    if (idx.isValid() && idx != current_item_index_) {
      row = idx.row();
      break;
    }
  }
  if (row == -1) row = previous_row(ignore_repeat_track);

  previous_item_index_ = row == -1 ? QPersistentModelIndex() : QPersistentModelIndex(index(row, 0));

  return row;

}

void Playlist::set_current_row(const int i, const AutoScroll autoscroll, const bool is_stopping, const bool force_inform) {

  const QPersistentModelIndex old_current_item_index = current_item_index_;
  QPersistentModelIndex new_current_item_index;
  if (i != -1) new_current_item_index = QPersistentModelIndex(index(i, 0, QModelIndex()));

  const bool is_previous_item = previous_item_index_.isValid() && previous_item_index_ == new_current_item_index;
  previous_item_index_ = QPersistentModelIndex();

  if (new_current_item_index != current_item_index_) ClearStreamMetadata();

  const int nextrow = next_row();
  if (nextrow != -1 && nextrow != i) {
    PlaylistItemPtr next_item = item_at(nextrow);
    if (next_item) {
      next_item->ClearStreamMetadata();
      Q_EMIT dataChanged(index(nextrow, 0), index(nextrow, ColumnCount - 1));
    }
  }

  current_item_index_ = new_current_item_index;
  if (current_item_index_.isValid()) {
    // When the same item is next, like with repeat track, it was already played.
    stopped_before_item_index_ = is_stopping && current_item_index_ != old_current_item_index ? current_item_index_ : QPersistentModelIndex();
  }
  removed_current_item_metadata_ = Song();
  removed_current_item_uuid_ = QUuid();
  stop_after_playing_song_ = false;

  // The item is played, so it's removed from the queue, also when it's not the first in the queue, otherwise it would be played again when it's next in the queue.
  if (current_item_index_.isValid()) {
    const int queue_row = queue_->PositionOf(current_item_index_);
    if (queue_row == 0) {
      queue_->TakeNext();
    }
    // When the playing item is played again, like when it's restarted or repeated, it was queued to be played again later, so it stays in the queue.
    else if (queue_row > 0 && current_item_index_ != old_current_item_index) {
      QList<int> queue_rows = QList<int>() << queue_row;
      queue_->Remove(queue_rows);
    }
  }

  if (current_item_index_ == old_current_item_index && !force_inform) {
    UpdateScrobblePoint();
    return;
  }

  if (old_current_item_index.isValid()) {
    Q_EMIT dataChanged(old_current_item_index, old_current_item_index.sibling(old_current_item_index.row(), ColumnCount - 1));
  }

  // Update the virtual index
  if (i == -1) {
    current_virtual_index_ = -1;
  }
  else if (ShuffleMode() != PlaylistSequence::ShuffleMode::Off && current_virtual_index_ == -1) {
    // This is the first thing we're playing so we want to make sure the array is shuffled
    ReshuffleIndices();

    // For shuffle modes that need to preserve track order within albums, don't move the track
    if (ShuffleMode() == PlaylistSequence::ShuffleMode::Albums || ShuffleMode() == PlaylistSequence::ShuffleMode::InsideAlbum || ShuffleMode() == PlaylistSequence::ShuffleMode::Grouping) {
      // Just find where the track ended up after ReshuffleIndices
      const int idx = static_cast<int>(virtual_items_.indexOf(i));
      current_virtual_index_ = idx == -1 ? 0 : idx;
    }
    else {
      const int idx = static_cast<int>(virtual_items_.indexOf(i));
      if (idx != -1) {
        virtual_items_.takeAt(idx);
        virtual_items_.prepend(i);
      }
      current_virtual_index_ = 0;
    }
  }
  else if (ShuffleMode() != PlaylistSequence::ShuffleMode::Off) {
    // The tracks up to the current virtual index are the ones played in this shuffle order, and the tracks after it are the ones left to play.
    // A track that is left to play is moved to just after the current position, instead of jumping to its position, which would skip the tracks before it.
    // A track that was played, for example when going back to the previous track, only moves the current position, so the order is kept and the next track is the one after it again.
    // With album and grouping shuffle, the tracks of the album or grouping that are left to play are moved together, in their order.
    const int virtual_index = static_cast<int>(virtual_items_.indexOf(i));
    if (virtual_index > current_virtual_index_ + 1) {
      QList<int> moved_items;
      QList<int> remaining_items;
      const PlaylistSequence::ShuffleMode shuffle_mode = ShuffleMode();
      if (shuffle_mode == PlaylistSequence::ShuffleMode::Albums || shuffle_mode == PlaylistSequence::ShuffleMode::Grouping) {
        const auto shuffle_key = [this, shuffle_mode](const int row) {
          const Song song = item_at(row)->EffectiveMetadata();
          return shuffle_mode == PlaylistSequence::ShuffleMode::Albums ? song.AlbumKey() : song.GroupingKey();
        };
        const QString key = shuffle_key(i);
        for (int j = current_virtual_index_ + 1; j < virtual_items_.count(); ++j) {
          if (shuffle_key(virtual_items_[j]) == key) {
            moved_items << virtual_items_[j];
          }
          else {
            remaining_items << virtual_items_[j];
          }
        }
      }
      else {
        moved_items << i;
        for (int j = current_virtual_index_ + 1; j < virtual_items_.count(); ++j) {
          if (j != virtual_index) remaining_items << virtual_items_[j];
        }
      }
      virtual_items_ = virtual_items_.mid(0, current_virtual_index_ + 1) + moved_items + remaining_items;
    }
    current_virtual_index_ = static_cast<int>(virtual_items_.indexOf(i));
  }
  else {
    current_virtual_index_ = i;
  }

  if (current_item_index_.isValid() && !is_stopping) {
    InformOfCurrentSongChange(false);
    Q_EMIT dataChanged(index(current_item_index_.row(), 0), index(current_item_index_.row(), ColumnCount - 1));
    Q_EMIT MaybeAutoscroll(autoscroll);
  }

  // The structure of a dynamic playlist is as follows:
  //   history - active song - future
  // We have to ensure that this invariant is maintained.
  if (dynamic_playlist_ && current_item_index_.isValid()) {

    // When advancing to a track after the history, also when the playlist was stopped, or the current item was removed.
    // A track in the history, other than the last played track, is also moved, otherwise the history after it would be played again as the future.
    // A track played with Previous is not moved, then the history ends at it, so Previous goes further back in the history, and Next plays the track after it again.
    if (i >= dynamic_history_length() || (i < dynamic_history_length() - 1 && !is_previous_item)) {
      // Move the new item one position ahead of the last item in the history.
      MoveItemWithoutUndo(current_item_index_.row(), dynamic_history_length());

      // Compute the number of new items that have to be inserted
      // This is not necessarily 1 because the user might have added or removed items manually.
      // Note that the future excludes the current item.
      // Items which are still being generated are not in the playlist yet, but they are part of the future, otherwise advancing again before they are inserted generates too many.
      const int count = static_cast<int>(dynamic_history_length() + 1 + dynamic_playlist_->GetDynamicFuture() - items_.count() - dynamic_items_pending_);
      if (count > 0) {
        InsertDynamicItems(count);
      }

      // Shrink the history, again this is not necessarily by 1, because the user might have moved items by hand.
      const int remove_count = dynamic_history_length() - dynamic_playlist_->GetDynamicHistory();
      if (0 < remove_count) RemoveItemsWithoutUndo(0, remove_count);
    }

    // The above actions make all commands on the undo stack invalid, so we better clear it.
    undo_stack_->clear();
  }

  if (current_item_index_.isValid()) {
    last_played_item_index_ = current_item_index_;
    removed_last_played_item_uuids_.clear();
    played_indexes_.append(current_item_index_);
    if (played_indexes_.count() > kMaxPlayedIndexes) {
      played_indexes_.remove(0, played_indexes_.count() - kMaxPlayedIndexes);
    }
    ScheduleSaveLastPlayed();
  }

  UpdateScrobblePoint();

}

void Playlist::InsertDynamicItems(const int count) {

  dynamic_items_pending_ += count;

  // Only generate one batch at a time, so the batches are inserted in the order they were requested, the next batch is generated when the previous one is inserted.
  if (dynamic_inserter_) {
    dynamic_items_queued_ += count;
    return;
  }

  PlaylistGeneratorInserter *inserter = NewDynamicInserter(count);
  inserter->Load(this, -1, false, false, false, dynamic_playlist_, count);

}

PlaylistGeneratorInserter *Playlist::NewDynamicInserter(const int count) {

  PlaylistGeneratorInserter *inserter = new PlaylistGeneratorInserter(task_manager_, collection_backend_, this);
  QObject::connect(inserter, &PlaylistGeneratorInserter::Error, this, &Playlist::Error);
  QObject::connect(inserter, &PlaylistGeneratorInserter::PlayRequested, this, &Playlist::PlayRequested);
  AddPendingInsert(inserter);

  dynamic_inserter_ = inserter;

  // Results for a dynamic playlist which was replaced or turned off in the meantime don't change the current one.
  const quint64 dynamic_generation = dynamic_generation_;

  // The items are no longer pending when they are generated, before they are inserted, since advancing while inserting would otherwise count them twice.
  QObject::connect(inserter, &PlaylistGeneratorInserter::Generated, this, [this, count, dynamic_generation](const bool empty) {
    if (dynamic_generation != dynamic_generation_) return;
    dynamic_items_pending_ -= count;
    // No more items, so the dynamic playlist ends.
    if (empty) {
      TurnOffDynamicPlaylist();
    }
    Q_EMIT DynamicItemsGenerated();
  });

  // The inserter deletes itself when the items are inserted, then generate the items requested in the meantime.
  QObject::connect(inserter, &QObject::destroyed, this, [this, dynamic_generation]() {
    if (dynamic_generation != dynamic_generation_ || !dynamic_playlist_ || dynamic_items_queued_ == 0) return;
    const int queued = dynamic_items_queued_;
    dynamic_items_queued_ = 0;
    PlaylistGeneratorInserter *next_inserter = NewDynamicInserter(queued);
    next_inserter->Load(this, -1, false, false, false, dynamic_playlist_, queued);
  });

  return inserter;

}

Qt::ItemFlags Playlist::flags(const QModelIndex &idx) const {

  if (idx.isValid()) {
    Qt::ItemFlags flags = Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled;
    if (item_at(idx.row())->OriginalMetadata().IsEditable() && column_is_editable(static_cast<Column>(idx.column()))) flags |= Qt::ItemIsEditable;
    return flags;
  }

  return Qt::ItemIsDropEnabled;

}

QStringList Playlist::mimeTypes() const {

  // Smart playlists have no URLs, they are only accepted by their own format.
  return QStringList() << u"text/uri-list"_s << QLatin1String(kRowsMimetype) << QLatin1String(PlaylistGeneratorMimeData::kMimeType);

}

Qt::DropActions Playlist::supportedDropActions() const {
  return Qt::MoveAction | Qt::CopyAction | Qt::LinkAction;
}

bool Playlist::dropMimeData(const QMimeData *data, Qt::DropAction action, const int row, const int column, const QModelIndex &parent_index) {

  Q_UNUSED(column)
  Q_UNUSED(parent_index)

  return InsertMimeData(data, action, row, false);

}

// Inserts the data in this playlist, which was just created for it, so it's renamed if the data is a playlist file with a name.
bool Playlist::DropMimeDataInNewPlaylist(const QMimeData *data, const Qt::DropAction action) {
  return InsertMimeData(data, action, -1, true);
}

bool Playlist::InsertMimeData(const QMimeData *data, const Qt::DropAction action, const int row, const bool new_playlist) {

  if (action == Qt::IgnoreAction) return false;

  bool play_now = false;
  bool enqueue_now = false;
  bool enqueue_next_now = false;

  if (const MimeData *mime_data = qobject_cast<const MimeData*>(data)) {
    if (mime_data->clear_first_) {
      // Clear() cancels the URLs still being loaded for the playlist being replaced, they would be inserted together with the new items.
      Clear();
    }
    play_now = mime_data->play_now_;
    enqueue_now = mime_data->enqueue_now_;
    enqueue_next_now = mime_data->enqueue_next_now_;
  }

  if (const SongMimeData *song_data = qobject_cast<const SongMimeData*>(data)) {
    // Dragged from a collection
    if (song_data->backend && Song::IsLinkedCollectionSource(song_data->backend->source())) {
      InsertSongItems<CollectionPlaylistItem>(song_data->songs, row, play_now, enqueue_now, enqueue_next_now);
    }
    else {
      InsertSongItems<SongPlaylistItem>(song_data->songs, row, play_now, enqueue_now, enqueue_next_now);
    }
  }
  else if (const PlaylistItemMimeData *item_mimedata = qobject_cast<const PlaylistItemMimeData*>(data)) {
    InsertItemCopies(item_mimedata->items_, row, play_now, enqueue_now, enqueue_next_now);
  }
  else if (const PlaylistGeneratorMimeData *generator_mimedata = qobject_cast<const PlaylistGeneratorMimeData*>(data)) {
    // In a dynamic playlist, the songs before the playing song are the history, which is removed while playing, so a normal playlist with songs is not turned into one.
    if (generator_mimedata->generator_->is_dynamic() && !new_playlist && !dynamic_playlist_ && (!items_.isEmpty() || has_unrestored_items())) {
      Q_EMIT NewDynamicPlaylistRequested(generator_mimedata->get_name_for_new_playlist(), generator_mimedata->generator_, play_now, enqueue_now, enqueue_next_now);
    }
    else {
      InsertSmartPlaylist(generator_mimedata->generator_, row, play_now, enqueue_now, enqueue_next_now);
    }
  }
  else if (const StreamSongMimeData *stream_song_mimedata = qobject_cast<const StreamSongMimeData*>(data)) {
    InsertStreamingItems(stream_song_mimedata->service, stream_song_mimedata->songs, row, play_now, enqueue_now, enqueue_next_now);
  }
  else if (const RadioMimeData *radio_mimedata = qobject_cast<const RadioMimeData*>(data)) {
    InsertRadioItems(radio_mimedata->songs, row, play_now, enqueue_now, enqueue_next_now);
  }
  else if (const PlaylistRowsMimeData *rows_mimedata = qobject_cast<const PlaylistRowsMimeData*>(data)) {
    // Dragged from a playlist of this instance
    // Rearranging it is tricky...

    // The source playlist can have been closed, and the rows removed, during the drag.
    Playlist *source_playlist = rows_mimedata->playlist();
    QList<int> source_rows = rows_mimedata->rows();
    if (!source_playlist || source_rows.isEmpty()) return false;

    std::stable_sort(source_rows.begin(), source_rows.end());  // Make sure we take them in order

    if (source_playlist == this) {
      // Dragged from this playlist - rearrange the items
      // When nothing is moved, there is nothing to undo, and an undo command would remove the commands which can be redone.
      if (RowsStayInPlace(source_rows, row)) return true;
      const int old_dynamic_future_length = dynamic_future_length();
      undo_stack_->push(new PlaylistUndoCommandMoveItems(this, source_rows, row));
      FillEmptyDynamicFuture(old_dynamic_future_length);
    }
    else {
      // Drag from a different playlist
      // Insert copies, so the items are not shared between the playlists.
      PlaylistItemPtrList items;
      items.reserve(source_rows.count());
      for (const int i : std::as_const(source_rows)) items << source_playlist->item_at(i)->Copy();

      InsertItemsWithUndo(items, row);
      LoadMissingMetadata(items);

      // Remove the items from the source playlist if it was a move event.
      // The rows are removed at once, and the removal can be undone regardless of the number of rows, so moved items can always be put back.
      if (action == Qt::MoveAction) {
        const int old_dynamic_future_length = source_playlist->dynamic_future_length();
        source_playlist->undo_stack()->push(new PlaylistUndoCommandRemoveItems(source_playlist, source_rows));
        source_playlist->FillEmptyDynamicFuture(old_dynamic_future_length);
      }
    }
  }
  else if (data->hasFormat(QLatin1String(kCddaMimeType))) {
    SongLoaderInserter *inserter = new SongLoaderInserter(task_manager_, tagger_client_, url_handlers_, collection_backend_);
    QObject::connect(inserter, &SongLoaderInserter::Error, this, &Playlist::Error);
    AddPendingInsert(inserter);
    inserter->LoadAudioCD(this, row, play_now, enqueue_now, enqueue_next_now);
  }
  else if (data->hasUrls()) {
    // URL list dragged from the file list or some other app, or rows dragged from a playlist of another instance
    InsertUrls(data->urls(), row, play_now, enqueue_now, enqueue_next_now, false, new_playlist);
  }
  else if (data->hasFormat(QLatin1String(kRowsMimetype))) {
    // Rows of another instance without URLs, the rows are only valid in the instance they were dragged from.
    return false;
  }

  return true;

}

// Returns true if the data are rows dragged from this playlist.
bool Playlist::IsDraggedFromThisPlaylist(const QMimeData *data) const {

  const PlaylistRowsMimeData *rows_mimedata = qobject_cast<const PlaylistRowsMimeData*>(data);
  return rows_mimedata && rows_mimedata->playlist() == this;

}

// If new_playlist is set, the playlist was just created for the URLs, and is renamed if they have a playlist file with a name.
void Playlist::InsertUrls(const QList<QUrl> &urls, const int pos, const bool play_now, const bool enqueue, const bool enqueue_next, const bool signal, const bool new_playlist) {

  SongLoaderInserter *inserter = new SongLoaderInserter(task_manager_, tagger_client_, url_handlers_, collection_backend_);
  QObject::connect(inserter, &SongLoaderInserter::Error, this, &Playlist::Error);
  AddPendingInsert(inserter);

  inserter->Load(this, pos, play_now, enqueue, enqueue_next, urls, signal, new_playlist);

}

void Playlist::AddPendingInsert(QObject *inserter) {

  ++pending_inserts_;
  QObject::connect(inserter, &QObject::destroyed, this, [this]() {
    --pending_inserts_;
    if (pending_inserts_ == 0) Q_EMIT PendingInsertsFinished();
  });

}

void Playlist::InsertSmartPlaylist(PlaylistGeneratorPtr generator, const int pos, const bool play_now, const bool enqueue, const bool enqueue_next, const bool signal) {

  Q_UNUSED(signal);

  // Hack: If the generator hasn't got a collection set then use the main one
  if (!generator->collection()) {
    generator->set_collection_backend(collection_backend_);
  }

  // Turn on the dynamic playlist first, so the items generated now are counted as pending for it.
  if (generator->is_dynamic()) {
    TurnOnDynamicPlaylist(generator);
    ScheduleSave();
  }

  PlaylistGeneratorInserter *inserter = nullptr;
  if (generator->is_dynamic()) {
    // Generate() returns the future of the dynamic playlist.
    const int count = generator->GetDynamicFuture();
    dynamic_items_pending_ += count;
    inserter = NewDynamicInserter(count);
  }
  else {
    inserter = new PlaylistGeneratorInserter(task_manager_, collection_backend_, this);
    QObject::connect(inserter, &PlaylistGeneratorInserter::Error, this, &Playlist::Error);
    AddPendingInsert(inserter);
    // The dynamic inserter is cancelled when the dynamic playlist is turned off.
    QObject::connect(this, &Playlist::PendingInsertsCancelled, inserter, &PlaylistGeneratorInserter::Cancel);
  }

  inserter->Load(this, pos, play_now, enqueue, enqueue_next, generator);

}

void Playlist::ResetDynamicItemsPending() {

  // Items still being generated for the previous dynamic playlist are not part of the future of the new one, and are not inserted when the dynamic playlist was cleared, turned off, repopulated or replaced.
  ++dynamic_generation_;
  dynamic_items_pending_ = 0;
  dynamic_items_queued_ = 0;
  if (dynamic_inserter_) {
    dynamic_inserter_->Cancel();
  }
  dynamic_inserter_.clear();

  Q_EMIT DynamicItemsGenerated();

}

void Playlist::TurnOnDynamicPlaylist(PlaylistGeneratorPtr gen) {

  dynamic_playlist_ = gen;
  ResetDynamicItemsPending();
  ShuffleModeChanged(PlaylistSequence::ShuffleMode::Off);
  Q_EMIT DynamicModeChanged(true);

}

// Returns true if the rows, in ascending order, are moved to where they already are.
bool Playlist::RowsStayInPlace(const QList<int> &source_rows, const int pos) const {

  const int first = source_rows.first();
  const int last = source_rows.last();
  if (last - first + 1 != static_cast<int>(source_rows.count())) return false;

  return pos < 0 ? last == static_cast<int>(items_.count()) - 1 : pos >= first && pos <= last + 1;

}

void Playlist::MoveItemWithoutUndo(const int source, const int dest) {
  MoveItemsWithoutUndo(QList<int>() << source, dest);
}

void Playlist::MoveItemsToRows(const QList<int> &new_rows) {

  const PlaylistItemPtrList old_items = items_;
  for (int row = 0; row < old_items.count(); ++row) {
    items_[new_rows[row]] = old_items[row];
  }
  InvalidateItemRows();

  // Update persistent indexes
  const QModelIndexList old_indexes = persistentIndexList();
  QModelIndexList new_indexes;
  new_indexes.reserve(old_indexes.count());
  for (const QModelIndex &idx : old_indexes) {
    new_indexes << index(new_rows[idx.row()], idx.column());
  }
  changePersistentIndexList(old_indexes, new_indexes);

  // Update virtual items, without shuffle they are in the order of the rows.
  if (ShuffleMode() != PlaylistSequence::ShuffleMode::Off) {
    for (int &virtual_item : virtual_items_) {
      virtual_item = new_rows[virtual_item];
    }
  }

}

void Playlist::MoveItemsWithoutUndo(const QList<int> &source_rows, int pos) {

  const int count = static_cast<int>(items_.count());
  const int moved_count = static_cast<int>(source_rows.count());

  // Reset the item to be played after the queued, it is the safer behavior, if we are not on a dynamic playlist
  if (!dynamic_playlist_) next_song_after_queued_ = -1;

  if (pos < 0) {
    pos = count;
  }

  // The moved items are inserted after the items before the position which are not moved.
  const int start = pos - static_cast<int>(std::count_if(source_rows.begin(), source_rows.end(), [pos](const int source_row) { return source_row < pos; }));

  QList<int> new_rows(count, -1);
  for (int i = 0; i < moved_count; ++i) {
    new_rows[source_rows[i]] = start + i;
    items_[source_rows[i]]->RemoveForegroundColor(kDynamicHistoryPriority);
  }
  int next_row = 0;
  for (int &new_row : new_rows) {
    if (new_row != -1) continue;
    if (next_row == start) next_row += moved_count;
    new_row = next_row++;
  }

  Q_EMIT layoutAboutToBeChanged();

  MoveItemsToRows(new_rows);

  // Update current virtual index
  if (current_item_index_.isValid()) {
    current_virtual_index_ = static_cast<int>(virtual_items_.indexOf(current_item_index_.row()));
  }
  else if (ShuffleMode() == PlaylistSequence::ShuffleMode::Off) {
    // The current item was removed, so keep the position with the rows around it, rows moved to the position are played next.
    int played_rows = current_virtual_index_ + 1;
    played_rows -= static_cast<int>(std::count_if(source_rows.begin(), source_rows.end(), [played_rows](const int source_row) { return source_row < played_rows; }));
    if (start < played_rows) played_rows += static_cast<int>(source_rows.count());
    current_virtual_index_ = played_rows - 1;
  }

  Q_EMIT layoutChanged();

  // The next and previous songs can be different now.
  Q_EMIT PlaylistChanged();

  ScheduleSave();

}

void Playlist::MoveItemsWithoutUndo(int start, const QList<int> &dest_rows) {

  const int count = static_cast<int>(items_.count());
  const int moved_count = static_cast<int>(dest_rows.count());

  // Reset the item to be played after the queued, it is the safer behavior, if we are not on a dynamic playlist
  if (!dynamic_playlist_) next_song_after_queued_ = -1;

  // This is the position the items were moved to, the moved items are after the items before the position which were not moved.
  start -= static_cast<int>(std::count_if(dest_rows.begin(), dest_rows.end(), [start](const int dest_row) { return dest_row < start; }));
  if (start < 0) {
    start = count - moved_count;
  }

  QList<int> new_rows(count, -1);
  QList<bool> is_dest_row(count, false);
  for (int i = 0; i < moved_count; ++i) {
    new_rows[start + i] = dest_rows[i];
    is_dest_row[dest_rows[i]] = true;
  }
  // The other items keep their order in the rows between them.
  int next_row = 0;
  for (int &new_row : new_rows) {
    if (new_row != -1) continue;
    while (is_dest_row[next_row]) ++next_row;
    new_row = next_row++;
  }

  Q_EMIT layoutAboutToBeChanged();

  MoveItemsToRows(new_rows);

  // Update current virtual index
  if (current_item_index_.isValid()) {
    current_virtual_index_ = static_cast<int>(virtual_items_.indexOf(current_item_index_.row()));
  }
  else if (ShuffleMode() == PlaylistSequence::ShuffleMode::Off) {
    // The current item was removed, so keep the position with the rows around it, like when moving the rows.
    int played_rows = current_virtual_index_ + 1;
    played_rows -= std::clamp(played_rows - start, 0, static_cast<int>(dest_rows.count()));
    for (const int dest_row : dest_rows) {
      if (dest_row < played_rows) ++played_rows;
    }
    current_virtual_index_ = played_rows - 1;
  }

  Q_EMIT layoutChanged();

  // The next and previous songs can be different now.
  Q_EMIT PlaylistChanged();

  ScheduleSave();

}

void Playlist::InsertItems(const PlaylistItemPtrList &itemsIn, const int pos, const bool play_now, const bool enqueue, const bool enqueue_next) {

  if (itemsIn.isEmpty()) {
    return;
  }

  // Reset the item to be played after the queued, it is the safer behavior, if we are not on a dynamic playlist
  if (!dynamic_playlist_) next_song_after_queued_ = -1;

  PlaylistItemPtrList items = itemsIn;

  InsertItemsWithUndo(items, pos, enqueue, enqueue_next);

  // Look up the row after inserting, since the playlist might have been sorted.
  if (play_now) {
    const int row = row_of(items.first());
    if (row != -1) {
      Q_EMIT PlayRequested(index(row, 0), AutoScroll::Maybe);
    }
  }

}

// Inserts copies of items which can already be in a playlist, so they are not shared, and loads the tags which were not loaded yet.
void Playlist::InsertItemCopies(const PlaylistItemPtrList &items, const int pos, const bool play_now, const bool enqueue, const bool enqueue_next) {

  PlaylistItemPtrList copies;
  copies.reserve(items.count());
  for (const PlaylistItemPtr &item : items) copies << item->Copy();

  InsertItems(copies, pos, play_now, enqueue, enqueue_next);
  LoadMissingMetadata(copies);

}

// Inserts the items through the undo stack, and auto-sorts afterwards if enabled, so that undo and redo replay the insert and the sort in the right order.
void Playlist::InsertItemsWithUndo(const PlaylistItemPtrList &items, const int requested_pos, const bool enqueue, const bool enqueue_next) {

  // The position can be out of range when it was stored while loading songs or generating a playlist, and rows were removed in the meantime, so append the items then.
  // This is done before creating the undo command, so it removes the items from the rows they were inserted at.
  const int pos = requested_pos < 0 || requested_pos > static_cast<int>(items_.count()) ? -1 : requested_pos;

  // Auto-sort here rather than in InsertItemsWithoutUndo(), since that is also run from inside undo commands, where pushing the sort command would corrupt the undo stack.
  const bool auto_sort = auto_sort_ && !is_loading_ && is_sorted_;

  if (items.count() > kUndoItemLimit) {
    // Too big to keep in the undo stack. Also clear the stack because it might have been invalidated.
    InsertItemsWithoutUndo(items, pos, enqueue, enqueue_next);
    if (auto_sort) {
      sort(static_cast<int>(sort_column_), sort_order_);
    }
    undo_stack_->clear();
    return;
  }

  // Group the insert and the sort, so they are undone in reverse order: the sort first, which puts the inserted items back at the rows the insert command removes.
  if (auto_sort) {
    undo_stack_->beginMacro(tr("add %n songs", "", static_cast<int>(items.count())));
  }
  undo_stack_->push(new PlaylistUndoCommandInsertItems(this, items, pos, enqueue, enqueue_next));
  if (auto_sort) {
    sort(static_cast<int>(sort_column_), sort_order_);
    undo_stack_->endMacro();
  }

}

// Modifies the playlist without changing the undo stack, used by the undo commands.
void Playlist::InsertItemsWithoutUndo(const PlaylistItemPtrList &items, const int pos, const bool enqueue, const bool enqueue_next) {

  if (items.isEmpty()) return;

  const int start = pos < 0 || pos > static_cast<int>(items_.count()) ? static_cast<int>(items_.count()) : pos;
  const int end = start + static_cast<int>(items.count()) - 1;

  bool has_generated_uuids = false;
  QList<QUuid> signal_track_ids;
  QUuid after_track_id;
  if (items_.length() > 0 && start > 0 && start <= static_cast<int>(items_.length())) {
    after_track_id = items_[start - 1]->uuid();
  }

  beginInsertRows(QModelIndex(), start, end);

  // Insert the items at once, inserting them one at a time moves all the items after them for each item.
  items_ = items_.first(start) + items + items_.sliced(start);
  InvalidateItemRows();

  for (const PlaylistItemPtr &item : items) {
    items_by_uuid_.insert(item->uuid(), item);

    if (Song::IsLinkedCollectionSource(item->source())) {
      const int id = item->EffectiveMetadata().id();
      if (id != -1) {
        collection_items_[item->EffectiveMetadata().source_id()].insert(id, item);
      }
    }

    if (item->uuid_generated()) {
      has_generated_uuids = true;
    }
    if (item->signal()) {
      signal_track_ids << item->uuid();
      item->set_signal(false);
    }

  }

  // Update virtual items
  const int count = static_cast<int>(items.count());
  for (int &virtual_item : virtual_items_) {
    if (virtual_item >= start) virtual_item += count;
  }
  const PlaylistSequence::ShuffleMode shuffle_mode = ShuffleMode();
  QList<int> new_rows;
  new_rows.reserve(count);
  for (int i = start; i <= end; ++i) {
    new_rows << i;
  }
  if (shuffle_mode == PlaylistSequence::ShuffleMode::All || shuffle_mode == PlaylistSequence::ShuffleMode::InsideAlbum) {
    MergeShuffledVirtualItems(new_rows);
  }
  else if (shuffle_mode == PlaylistSequence::ShuffleMode::Albums || shuffle_mode == PlaylistSequence::ShuffleMode::Grouping) {
    // These are reshuffled below, the new items are added after the played items.
    virtual_items_ << new_rows;
  }
  else {
    // With shuffle off the virtual items are in order, so the new items go to the same position, inserted at once.
    virtual_items_ = virtual_items_.first(start) + new_rows + virtual_items_.sliced(start);
  }

  endInsertRows();

  Q_ASSERT(items_.count() == virtual_items_.count());

  // Update current virtual index
  if (current_item_index_.isValid()) {
    current_virtual_index_ = static_cast<int>(virtual_items_.indexOf(current_item_index_.row()));
  }
  else if (shuffle_mode == PlaylistSequence::ShuffleMode::Off && current_virtual_index_ >= start) {
    current_virtual_index_ += count;
  }
  RestorePositionOfRemovedCurrentItem(new_rows);
  RestoreRemovedLastPlayedItem(new_rows);

  if (!signal_track_ids.isEmpty()) {
    Q_EMIT PlaylistItemsAdded(id_, signal_track_ids, after_track_id);
  }

  if (enqueue) {
    QModelIndexList indexes;
    indexes.reserve(end - start + 1);
    for (int i = start; i <= end; ++i) {
      indexes << index(i, 0);
    }
    queue_->ToggleTracks(indexes);
  }

  if (enqueue_next) {
    QModelIndexList indexes;
    indexes.reserve(end - start + 1);
    for (int i = start; i <= end; ++i) {
      indexes << index(i, 0);
    }
    queue_->InsertFirst(indexes);
  }

  if (shuffle_mode == PlaylistSequence::ShuffleMode::Albums || shuffle_mode == PlaylistSequence::ShuffleMode::Grouping) {
    ReshuffleIndicesAfterInsert();
  }

  if (has_generated_uuids) {
    ForceScheduleSave();
  }
  else {
    ScheduleSave();
  }

}

void Playlist::RestorePositionOfRemovedCurrentItem(const QList<int> &inserted_rows) {

  if (current_item_index_.isValid() || removed_current_item_uuid_.isNull()) return;

  const QList<int>::const_iterator it = std::find_if(inserted_rows.begin(), inserted_rows.end(), [this](const int row) { return items_[row]->uuid() == removed_current_item_uuid_; });
  if (it == inserted_rows.end()) return;

  // The item was already played, so continue after it instead of playing it again.
  const int virtual_index = static_cast<int>(virtual_items_.indexOf(*it));
  if (ShuffleMode() == PlaylistSequence::ShuffleMode::Off) {
    current_virtual_index_ = virtual_index;
  }
  else {
    // With shuffle, the inserted items are after the position, so move the item to the end of the played items.
    ++current_virtual_index_;
    virtual_items_.move(virtual_index, current_virtual_index_);
  }

}

void Playlist::RestoreRemovedLastPlayedItem(const QList<int> &inserted_rows) {

  if (removed_last_played_item_uuids_.isEmpty()) return;

  for (const int row : inserted_rows) {
    const qsizetype i = removed_last_played_item_uuids_.indexOf(items_[row]->uuid());
    if (i == -1) continue;
    last_played_item_index_ = index(row);
    // The items removed before this one are still removed.
    removed_last_played_item_uuids_.resize(i);
    return;
  }

}

void Playlist::ReshuffleIndicesAfterInsert() {

  if (current_virtual_index_ < 0) {
    ReshuffleIndices();
    return;
  }

  // Keep the position, and only reshuffle the items which are left to play, otherwise items which were already played are played again.
  const int position = current_virtual_index_;
  const QList<int> played_items = virtual_items_.first(position + 1);
  virtual_items_.remove(0, position + 1);
  ReshuffleIndices();

  // Continue with the album or grouping of the current item, also when it was removed.
  const bool albums = ShuffleMode() == PlaylistSequence::ShuffleMode::Albums;
  const Song current_song = current_item_index_.isValid() ? current_item_metadata() : removed_current_item_metadata_;
  const QString current_key = albums ? current_song.AlbumKey() : current_song.GroupingKey();
  std::stable_partition(virtual_items_.begin(), virtual_items_.end(), [this, albums, &current_key](const int row) {
    const Song song = items_[row]->EffectiveMetadata();
    return (albums ? song.AlbumKey() : song.GroupingKey()) == current_key;
  });

  virtual_items_ = played_items + virtual_items_;
  current_virtual_index_ = position;

}

void Playlist::MergeShuffledVirtualItems(QList<int> new_rows) {

  // Insert the new items at random positions after the current virtual index, so the existing shuffle order is kept.
  // The new items are shuffled and merged with the following virtual items in one pass, each position takes a new item with the probability of the new items left, which gives the same result as inserting each new item at a random position, without moving the following virtual items for each new item.
  const qsizetype count = new_rows.count();
  std::mt19937 rng{std::random_device{}()};
  std::shuffle(new_rows.begin(), new_rows.end(), rng);
  const qsizetype first_position = std::clamp(current_virtual_index_ + 1, 0, static_cast<int>(virtual_items_.count()));
  QList<int> merged_rows;
  merged_rows.reserve(virtual_items_.count() - first_position + count);
  qsizetype virtual_index = first_position;
  qsizetype new_index = 0;
  for (qsizetype positions_left = virtual_items_.count() - first_position + count; positions_left > 0; --positions_left) {
    std::uniform_int_distribution<qsizetype> dist(0, positions_left - 1);
    if (dist(rng) < count - new_index) {
      merged_rows << new_rows[new_index++];
    }
    else {
      merged_rows << virtual_items_[virtual_index++];
    }
  }
  virtual_items_ = virtual_items_.first(first_position) + merged_rows;

}

void Playlist::InsertCollectionItems(const SongList &songs, const int pos, const bool play_now, const bool enqueue, const bool enqueue_next, const bool signal) {
  InsertSongItems<CollectionPlaylistItem>(songs, pos, play_now, enqueue, enqueue_next, signal);
}

void Playlist::InsertSongs(const SongList &songs, const int pos, const bool play_now, const bool enqueue, const bool enqueue_next, const bool signal) {
  InsertSongItems<SongPlaylistItem>(songs, pos, play_now, enqueue, enqueue_next, signal);
}

// Loads the metadata of the items in the playlist which only have the filename, since their playlist was closed, or they were copied, before it was loaded.
void Playlist::LoadMissingMetadata(const PlaylistItemPtrList &items) {

  if (!task_manager_ || !tagger_client_ || !collection_backend_ || file_tasks_cancelled_) return;

  SongList songs;
  QSet<QUuid> uuids;
  for (const PlaylistItemPtr &item : items) {
    if (item->source() != Song::Source::LocalFile) continue;
    const Song song = item->OriginalMetadata();
    // The modification time is set when the file is read, the tracks of a CUE sheet are loaded with the CUE sheet.
    if (!song.url().isLocalFile() || song.has_cue() || song.mtime() > 0) continue;
    songs << song;
    uuids << item->uuid();
  }
  if (songs.isEmpty()) return;

  SongLoaderInserter *inserter = new SongLoaderInserter(task_manager_, tagger_client_, url_handlers_, collection_backend_);
  AddPendingInsert(inserter);
  inserter->LoadMetadata(this, songs, uuids);

}

QList<QUuid> Playlist::InsertSongsOrCollectionItems(const SongList &songs, const QString &playlist_name, const int pos, const bool play_now, const bool enqueue, const bool enqueue_next, const bool signal) {

  if (!playlist_name.isEmpty()) {
    Q_EMIT Rename(id_, playlist_name);
  }

  PlaylistItemPtrList items;
  items.reserve(songs.count());
  QList<QUuid> uuids;
  uuids.reserve(songs.count());
  for (const Song &song : songs) {
    const PlaylistItemPtr item = PlaylistItem::NewFromSong(song, signal);
    items << item;
    uuids << item->uuid();
  }

  InsertItems(items, pos, play_now, enqueue, enqueue_next);

  return uuids;

}

void Playlist::InsertStreamingItems(StreamingServicePtr service, const SongList &songs, const int pos, const bool play_now, const bool enqueue, const bool enqueue_next, const bool signal) {

  PlaylistItemPtrList playlist_items;
  playlist_items.reserve(songs.count());
  for (const Song &song : songs) {
    playlist_items << make_shared<StreamServicePlaylistItem>(service, song, signal);
  }

  InsertItems(playlist_items, pos, play_now, enqueue, enqueue_next);

}

void Playlist::InsertRadioItems(const SongList &songs, const int pos, const bool play_now, const bool enqueue, const bool enqueue_next, const bool signal) {

  PlaylistItemPtrList playlist_items;
  playlist_items.reserve(songs.count());
  for (const Song &song : songs) {
    playlist_items << make_shared<RadioStreamPlaylistItem>(song, signal);
  }

  InsertItems(playlist_items, pos, play_now, enqueue, enqueue_next);

}

// Returns the undo commands, including the commands in macros, an auto-sorted insert is a macro with the insert and sort commands as its children.
QList<QUndoCommand*> Playlist::UndoCommands() const {

  QList<QUndoCommand*> undo_commands;
  for (int y = 0; y < undo_stack_->count(); y++) {
    QUndoCommand *undo_command = const_cast<QUndoCommand*>(undo_stack_->command(y));
    if (undo_command->childCount() > 0) {
      for (int c = 0; c < undo_command->childCount(); ++c) {
        undo_commands << const_cast<QUndoCommand*>(undo_command->child(c));
      }
    }
    else {
      undo_commands << undo_command;
    }
  }

  return undo_commands;

}

// Returns the items of an insert or remove command, these can be taken out of the playlist.
PlaylistItemPtrList Playlist::UndoCommandItems(const QUndoCommand *undo_command) {

  if (const PlaylistUndoCommandInsertItems *undo_command_insert = dynamic_cast<const PlaylistUndoCommandInsertItems*>(undo_command)) {
    return undo_command_insert->items();
  }

  if (const PlaylistUndoCommandRemoveItems *undo_command_remove = dynamic_cast<const PlaylistUndoCommandRemoveItems*>(undo_command)) {
    return undo_command_remove->items();
  }

  return PlaylistItemPtrList();

}

void Playlist::UpdateItems(SongList songs, const QSet<QUuid> &uuids) {

  qLog(Debug) << "Updating playlist with new tracks' info";

  // Walk through the playlist's items, and look up the song for each item by URL: if an item corresponds to a song, update the item with the new metadata, and don't use that song again.
  // Songs with the same URL, such as the tracks of a CUE sheet, are used in their order.
  // And we also update the undo actions.
  QHash<QUrl, SongList> songs_by_url;
  for (const Song &song : std::as_const(songs)) {
    songs_by_url[song.url()] << song;
  }

  const QList<QUndoCommand*> undo_commands = UndoCommands();

  // The replaced items are kept, so their addresses are not reused until the sort and shuffle commands are updated below.
  PlaylistItemPtrList replaced_items;
  QHash<const PlaylistItem*, PlaylistItemPtr> replacements;

  // Returns the loaded song for an item, or an invalid song if the item is already loaded or there is no song for it.
  const auto take_loaded_song = [&songs_by_url, &uuids](const PlaylistItemPtr &item) -> Song {
    if (!uuids.isEmpty() && !uuids.contains(item->uuid())) return Song();
    const Song metadata = item->OriginalMetadata();
    // Streams have no tags to load, the metadata they were inserted with can have been edited or fetched since then.
    if (metadata.is_stream()) return Song();
    if (metadata.filetype() != Song::FileType::Unknown && metadata.filetype() != Song::FileType::Stream && metadata.filetype() != Song::FileType::CDDA && metadata.init_from_file()) {
      return Song();
    }
    QHash<QUrl, SongList>::iterator songs_it = songs_by_url.find(metadata.url());
    if (songs_it == songs_by_url.end()) return Song();
    const Song song = songs_it->takeFirst();
    if (songs_it->isEmpty()) songs_by_url.erase(songs_it);
    return song;
  };

  // The item is kept when possible, since it can be in use, like by the tag editor, or by an edit which is being written to the file.
  // Returns the new item when the song has another source, like when it was added to the collection, which needs another type of item, otherwise null.
  const auto update_item = [](const PlaylistItemPtr &item, const Song &song) -> PlaylistItemPtr {
    if (song.source() == item->source()) {
      item->SetOriginalMetadata(song);
      item->UpdateStreamMetadata(song);
      return nullptr;
    }

    const PlaylistItemPtr new_item = PlaylistItem::NewFromSong(song);
    // It's still the same track, also when it's playing, so keep the track ID used for MPRIS, the bitrate from the engine, and whether it's skipped.
    new_item->set_uuid(item->uuid());
    new_item->SetShouldSkip(item->GetShouldSkip());
    if (item->HasStreamMetadata()) {
      new_item->SetStreamMetadata(item->EffectiveMetadata());
      new_item->UpdateStreamMetadata(song);
    }
    return new_item;
  };

  const PlaylistItemPtr old_current_item = current_item();
  const Song old_current_metadata = current_item_metadata();
  bool current_item_updated = false;
  QList<QUuid> updated_uuids;

  // The items which are done, so items in the playlist are not looked up again for the undo commands.
  QSet<const PlaylistItem*> checked_items;

  for (int i = 0; i < items_.size() && !songs_by_url.isEmpty(); i++) {
    const PlaylistItemPtr item = items_.value(i);
    checked_items << &*item;
    const Song song = take_loaded_song(item);
    if (!song.is_valid()) continue;

    // The item was edited and the file not read again yet, so the song can have been loaded before the edit was written.
    // The file is read again after the edit is written, the loaded song is only used if that fails.
    if (item->save_generation() > 0) {
      ReloadItem(index(i, 0), item, true, item->save_generation(), song);
      continue;
    }

    if (item == old_current_item) current_item_updated = true;
    updated_uuids << item->uuid();

    const PlaylistItemPtr new_item = update_item(item, song);
    if (!new_item) {
      Q_EMIT dataChanged(index(i, 0), index(i, ColumnCount - 1));
      continue;
    }

    // The new item can be from another source, so the old item is removed with its own ID and source.
    const int old_song_id = item->EffectiveMetadata().id();
    const int old_song_source_id = item->EffectiveMetadata().source_id();
    if (old_song_id != -1) collection_items_[old_song_source_id].remove(old_song_id, item);
    if (song.is_linked_collection_song()) {
      collection_items_[song.source_id()].insert(song.id(), new_item);
    }
    items_by_uuid_.remove(item->uuid());
    items_by_uuid_.insert(new_item->uuid(), new_item);
    items_[i] = new_item;
    InvalidateItemRows();
    Q_EMIT dataChanged(index(i, 0), index(i, ColumnCount - 1));

    replaced_items << item;
    replacements.insert(&*item, new_item);
  }

  // Items can have been taken out of the playlist while they were loading, by undoing the insert or removing them, then they are only in the undo commands, which would put the items back without the loaded songs.
  for (const QUndoCommand *undo_command : undo_commands) {
    const PlaylistItemPtrList command_items = UndoCommandItems(undo_command);
    for (const PlaylistItemPtr &item : command_items) {
      if (songs_by_url.isEmpty()) break;
      if (checked_items.contains(&*item)) continue;
      checked_items << &*item;
      const Song song = take_loaded_song(item);
      // An edited item keeps the edit, its other tags are read when the playlist is opened the next time.
      if (!song.is_valid() || item->save_generation() > 0) continue;
      const PlaylistItemPtr new_item = update_item(item, song);
      if (!new_item) continue;
      replaced_items << item;
      replacements.insert(&*item, new_item);
    }
  }

  if (!replacements.isEmpty()) {
    // Insert, remove, sort and shuffle commands store the items, so they must also replace them, or undo and redo bring back the old items.
    // They are updated once for all items, and matched by the item itself, so items sharing a URL, such as the tracks of a CUE sheet, each keep their own loaded item.
    for (QUndoCommand *undo_command : undo_commands) {
      if (PlaylistUndoCommandInsertItems *undo_command_insert = dynamic_cast<PlaylistUndoCommandInsertItems*>(undo_command)) {
        undo_command_insert->ReplaceItems(replacements);
      }
      else if (PlaylistUndoCommandRemoveItems *undo_command_remove = dynamic_cast<PlaylistUndoCommandRemoveItems*>(undo_command)) {
        undo_command_remove->ReplaceItems(replacements);
      }
      else if (PlaylistUndoCommandReOrderItems *undo_command_reorder = dynamic_cast<PlaylistUndoCommandReOrderItems*>(undo_command)) {
        undo_command_reorder->ReplaceItems(replacements);
      }
    }
  }

  // The songs were added without their tags, so MPRIS clients which got them with the filename as title need the loaded metadata.
  for (const QUuid &uuid : std::as_const(updated_uuids)) {
    Q_EMIT PlaylistItemMetadataChanged(id_, uuid);
  }

  // The new metadata of the playing item must be shown, like when it's changed, and if the item was replaced, the player must use the new item.
  const PlaylistItemPtr new_current_item = current_item();
  if (current_item_updated && new_current_item) {
    if (new_current_item != old_current_item) {
      Q_EMIT CurrentItemReplaced(old_current_item, new_current_item);
    }
    const Song new_metadata = new_current_item->EffectiveMetadata();
    InformOfCurrentSongChange(MinorMetadataChange(old_current_metadata, new_metadata));
    if (new_metadata.length_nanosec() != old_current_metadata.length_nanosec()) {
      UpdateScrobblePoint();
    }
  }

  Q_EMIT PlaylistChanged();

  ScheduleSave();

}

QMimeData *Playlist::mimeData(const QModelIndexList &indexes) const {

  if (indexes.isEmpty()) return nullptr;

  // We only want one index per row, but we can't just take column 0 because the user might have hidden it.
  const int first_column = indexes.first().column();

  QModelIndexList row_indexes;
  for (const QModelIndex &idx : indexes) {
    if (idx.column() == first_column) row_indexes << idx;
  }

  // The indexes are in the order they were selected, other programs should get the songs in the order of the playlist.
  std::sort(row_indexes.begin(), row_indexes.end());

  QList<QUrl> urls;
  QList<int> rows;
  urls.reserve(row_indexes.count());
  rows.reserve(row_indexes.count());
  for (const QModelIndex &idx : std::as_const(row_indexes)) {
    urls << items_[idx.row()]->OriginalUrl();
    rows << idx.row();
  }

  QBuffer buffer;
  if (!buffer.open(QIODevice::WriteOnly)) {
    return nullptr;
  }
  QDataStream stream(&buffer);

  stream << rows;
  buffer.close();

  // When the rows are dropped in this instance, Qt passes this object to the drop, so the playlist and the rows are taken from it, not from the data, which can be from another instance.
  // The rows are kept as persistent indexes, the rows can change during the drag.
  QMimeData *mimedata = new PlaylistRowsMimeData(const_cast<Playlist*>(this), row_indexes);
  mimedata->setUrls(urls);
  mimedata->setData(QLatin1String(kRowsMimetype), buffer.data());

  return mimedata;

}

namespace {

inline QString TitleForSorting(const Song &song) {
  return song.titlesort().isEmpty() ? song.PrettyTitle() : song.titlesort();
}

inline bool CompareStr(const QString &a, const QString &b) {
  return QString::localeAwareCompare(a.toLower(), b.toLower()) < 0;
}

template<typename T>
inline bool CompareVal(const T &a, const T &b) {
  return a < b;
}

}  // namespace

bool Playlist::CompareItems(const Column column, const Qt::SortOrder sort_order, PlaylistItemPtr _a, PlaylistItemPtr _b) {

  PlaylistItemPtr a = (sort_order == Qt::AscendingOrder) ? _a : _b;
  PlaylistItemPtr b = (sort_order == Qt::AscendingOrder) ? _b : _a;

  const Song &ma = a->EffectiveMetadata();
  const Song &mb = b->EffectiveMetadata();

  switch (column) {
    case Column::Title:                     return CompareStr(TitleForSorting(ma), TitleForSorting(mb));
    case Column::TitleSort:                 return CompareStr(ma.titlesort(), mb.titlesort());
    case Column::Artist:                    return CompareStr(ma.effective_artistsort(), mb.effective_artistsort());
    case Column::ArtistSort:                return CompareStr(ma.artistsort(), mb.artistsort());
    case Column::Album:                     return CompareStr(ma.effective_albumsort(), mb.effective_albumsort());
    case Column::AlbumSort:                 return CompareStr(ma.albumsort(), mb.albumsort());
    case Column::Length:                    return CompareVal(ma.length_nanosec(), mb.length_nanosec());
    case Column::Track:                     return CompareVal(ma.track(), mb.track());
    case Column::Disc:                      return CompareVal(ma.disc(), mb.disc());
    case Column::Year:                      return CompareVal(ma.year(), mb.year());
    case Column::OriginalYear:              return CompareVal(ma.effective_originalyear(), mb.effective_originalyear());
    case Column::Genre:                     return CompareStr(ma.genre(), mb.genre());
    case Column::AlbumArtist:               return CompareStr(ma.playlist_effective_albumartistsort(), mb.playlist_effective_albumartistsort());
    case Column::AlbumArtistSort:           return CompareStr(ma.albumartistsort(), mb.albumartistsort());
    case Column::Composer:                  return CompareStr(ma.effective_composersort(), mb.effective_composersort());
    case Column::ComposerSort:              return CompareStr(ma.composersort(), mb.composersort());
    case Column::Performer:                 return CompareStr(ma.effective_performersort(), mb.effective_performersort());
    case Column::PerformerSort:             return CompareStr(ma.performersort(), mb.performersort());
    case Column::Grouping:                  return CompareStr(ma.grouping(), mb.grouping());

    case Column::PlayCount:                 return CompareVal(ma.playcount(), mb.playcount());
    case Column::SkipCount:                 return CompareVal(ma.skipcount(), mb.skipcount());
    case Column::LastPlayed:                return CompareVal(ma.lastplayed(), mb.lastplayed());

    case Column::Bitrate:                   return CompareVal(ma.bitrate(), mb.bitrate());
    case Column::Samplerate:                return CompareVal(ma.samplerate(), mb.samplerate());
    case Column::Bitdepth:                  return CompareVal(ma.bitdepth(), mb.bitdepth());
    case Column::URL:                       return CompareStr(a->OriginalUrl().path(), b->OriginalUrl().path());
    case Column::BaseFilename:              return CompareStr(ma.basefilename(), mb.basefilename());
    case Column::Filesize:                  return CompareVal(ma.filesize(), mb.filesize());
    case Column::Filetype:                  return CompareStr(Song::TextForFiletype(ma.filetype()), Song::TextForFiletype(mb.filetype()));
    case Column::DateModified:              return CompareVal(ma.mtime(), mb.mtime());
    case Column::DateCreated:               return CompareVal(ma.ctime(), mb.ctime());

    case Column::Comment:                   return CompareStr(ma.comment(), mb.comment());
    case Column::Source:                    return CompareStr(Song::DescriptionForSource(ma.source()), Song::DescriptionForSource(mb.source()));

    case Column::Rating:                    return CompareVal(ma.rating(), mb.rating());

    case Column::HasCUE:                    return CompareVal(ma.has_cue(), mb.has_cue());

    case Column::EBUR128IntegratedLoudness: return CompareVal(ma.ebur128_integrated_loudness_lufs(), mb.ebur128_integrated_loudness_lufs());
    case Column::EBUR128LoudnessRange:      return CompareVal(ma.ebur128_loudness_range_lu(), mb.ebur128_loudness_range_lu());

    case Column::BPM:                       return CompareVal(ma.bpm(), mb.bpm());
    case Column::Mood:                      return CompareStr(ma.mood(), mb.mood());
    case Column::InitialKey:                return CompareStr(ma.initial_key(), mb.initial_key());

    case Column::Moodbar:
    case Column::ColumnCount:
      break;
  }

  return false;

}

QString Playlist::column_name(const Column column) {

  switch (column) {
    case Column::Title:                     return tr("Title");
    case Column::TitleSort:                 return tr("Title Sort");
    case Column::Artist:                    return tr("Artist");
    case Column::ArtistSort:                return tr("Artist Sort");
    case Column::Album:                     return tr("Album");
    case Column::AlbumSort:                 return tr("Album Sort");
    case Column::Track:                     return tr("Track");
    case Column::Disc:                      return tr("Disc");
    case Column::Length:                    return tr("Length");
    case Column::Year:                      return tr("Year");
    case Column::OriginalYear:              return tr("Original Year");
    case Column::Genre:                     return tr("Genre");
    case Column::AlbumArtist:               return tr("Album Artist");
    case Column::AlbumArtistSort:           return tr("Album Artist Sort");
    case Column::Composer:                  return tr("Composer");
    case Column::ComposerSort:              return tr("Composer Sort");
    case Column::Performer:                 return tr("Performer");
    case Column::PerformerSort:             return tr("Performer Sort");
    case Column::Grouping:                  return tr("Grouping");

    case Column::PlayCount:                 return tr("Play Count");
    case Column::SkipCount:                 return tr("Skip Count");
    case Column::LastPlayed:                return tr("Last Played");

    case Column::Samplerate:                return tr("Sample Rate");
    case Column::Bitdepth:                  return tr("Bit Depth");
    case Column::Bitrate:                   return tr("Bitrate");

    case Column::URL:                       return tr("URL");
    case Column::BaseFilename:              return tr("File Name (without path)");
    case Column::Filesize:                  return tr("File Size");
    case Column::Filetype:                  return tr("File Type");
    case Column::DateModified:              return tr("Date Modified");
    case Column::DateCreated:               return tr("Date Created");

    case Column::Comment:                   return tr("Comment");
    case Column::Source:                    return tr("Source");
    case Column::Moodbar:                   return tr("Moodbar");
    case Column::Rating:                    return tr("Rating");
    case Column::HasCUE:                    return tr("CUE");

    case Column::EBUR128IntegratedLoudness: return tr("Integrated Loudness");
    case Column::EBUR128LoudnessRange:      return tr("Loudness Range");

    case Column::BPM:                       return tr("BPM");
    case Column::Mood:                      return tr("Mood");
    case Column::InitialKey:                return tr("Initial key");

    case Column::ColumnCount:
      break;
  }

  return ""_L1;

}

QString Playlist::abbreviated_column_name(const Column column) {

  const QString &column_name = Playlist::column_name(column);

  switch (column) {
    case Column::Disc:
    case Column::PlayCount:
    case Column::SkipCount:
    case Column::Track:
      return QStringLiteral("%1#").arg(column_name[0]);
    default:
      return column_name;
  }

}

void Playlist::sort(const int sort_column_number, const Qt::SortOrder sort_order) {

  // When the view is set to the playlist, the header sorts it by the sort indicator of the playlist shown before, which is not the sort state of this playlist.
  if (ignore_sorting_) return;

  // The saved items are not in the playlist yet, sort when they are restored.
  if (restoring_ && !cancel_restore_) {
    pending_sort_ = PendingSort { sort_column_number, sort_order };
    return;
  }

  // Remember the state before this operation, so the undo command can restore it (and the header's sort indicator along with it) on undo/redo.
  const bool old_is_sorted = is_sorted_;
  const Column old_column = sort_column_;
  const Qt::SortOrder old_order = sort_order_;

  // sort_column_number is -1 when the header's sort indicator is cleared (e.g. when resetting columns to their defaults): just stop treating the playlist as sorted, without reordering it.
  if (sort_column_number < 0) {
    if (!old_is_sorted) return;
    undo_stack_->push(new PlaylistUndoCommandSortItems(this, old_is_sorted, old_column, old_order, false, sort_column_, sort_order_, items_));
    return;
  }

  const Column sort_column = static_cast<Column>(sort_column_number);

  PlaylistItemPtrList new_items = items_;
  PlaylistItemPtrList::iterator begin = new_items.begin();
  // The history and the current item of a dynamic playlist are not sorted, also when it's stopped.
  begin += dynamic_history_length();

  if (sort_column == Column::Album) {
    // When sorting by album, also take into account discs and tracks.
    std::stable_sort(begin, new_items.end(), std::bind(&Playlist::CompareItems, Column::Track, sort_order, std::placeholders::_1, std::placeholders::_2));
    std::stable_sort(begin, new_items.end(), std::bind(&Playlist::CompareItems, Column::Disc, sort_order, std::placeholders::_1, std::placeholders::_2));
    std::stable_sort(begin, new_items.end(), std::bind(&Playlist::CompareItems, Column::Album, sort_order, std::placeholders::_1, std::placeholders::_2));
  }
  else {
    std::stable_sort(begin, new_items.end(), std::bind(&Playlist::CompareItems, sort_column, sort_order, std::placeholders::_1, std::placeholders::_2));
  }

  undo_stack_->push(new PlaylistUndoCommandSortItems(this, old_is_sorted, old_column, old_order, true, sort_column, sort_order, new_items));

}

void Playlist::DropPendingSort() {

  if (!pending_sort_) return;

  pending_sort_.reset();

  // The header shows the sort which is dropped.
  Q_EMIT SortStateChanged(is_sorted_, sort_column_, sort_order_);

}

// Used by the sort undo command.
void Playlist::SetSortState(const bool is_sorted, const Column sort_column, const Qt::SortOrder sort_order) {

  const bool changed = is_sorted != is_sorted_ || (is_sorted && (sort_column != sort_column_ || sort_order != sort_order_));

  is_sorted_ = is_sorted;
  sort_column_ = sort_column;
  sort_order_ = sort_order;
  sort_state_changed_ = true;

  Q_EMIT SortStateChanged(is_sorted_, sort_column_, sort_order_);

  // The sort state of each playlist is saved, so the playlist is sorted the same way, and the header shows it, when it's restored.
  if (changed && playlist_backend_) {
    playlist_backend_->SavePlaylistSortAsync(id_, is_sorted_ ? static_cast<int>(sort_column_) : -1, sort_order_);
  }

}

// Maps each item to its first row, like PlaylistItemPtrList::indexOf(), for looking up the rows of many items without scanning the list for each item.
QHash<const PlaylistItem*, int> Playlist::FirstRowsOfItems(const PlaylistItemPtrList &items) {

  QHash<const PlaylistItem*, int> rows;
  rows.reserve(items.size());
  for (int i = 0; i < items.size(); ++i) {
    const PlaylistItem *item = &*items[i];
    if (!rows.contains(item)) rows.insert(item, i);
  }
  return rows;

}

void Playlist::ReOrderWithoutUndo(const PlaylistItemPtrList &new_items) {

  Q_EMIT layoutAboutToBeChanged();

  PlaylistItemPtrList old_items = items_;
  items_ = new_items;
  InvalidateItemRows();

  QHash<const PlaylistItem*, int> new_rows;
  for (int i = 0; i < new_items.length(); ++i) {
    new_rows[&*new_items[i]] = i;
  }

  const QModelIndexList indexes = persistentIndexList();
  for (const QModelIndex &idx : indexes) {
    const PlaylistItem *item = &*old_items[idx.row()];
    changePersistentIndex(idx, index(new_rows[item], idx.column(), idx.parent()));
  }

  // Update virtual items
  if (ShuffleMode() != PlaylistSequence::ShuffleMode::Off) {
    const QHash<const PlaylistItem*, int> new_rows_of_items = FirstRowsOfItems(items_);
    const QList<int> old_virtual_items = virtual_items_;
    for (int i = 0; i < virtual_items_.count(); ++i) {
      virtual_items_[i] = new_rows_of_items.value(&*old_items[old_virtual_items[i]], -1);
    }
  }

  // Update current virtual index
  if (current_item_index_.isValid()) {
    current_virtual_index_ = static_cast<int>(virtual_items_.indexOf(current_item_index_.row()));
  }
  // The position is -1 also when the current item was removed from the first row.
  else if (ShuffleMode() == PlaylistSequence::ShuffleMode::Off && !old_items.isEmpty() && (current_virtual_index_ >= 0 || !removed_current_item_uuid_.isNull())) {
    // The current item was removed, so continue with the same next item, or after the previous item when there is no next item.
    const int next_row = current_virtual_index_ + 1;
    if (next_row < old_items.count()) {
      current_virtual_index_ = new_rows.value(&*old_items[next_row]) - 1;
    }
    else {
      current_virtual_index_ = new_rows.value(&*old_items.last());
    }
  }

  Q_EMIT layoutChanged();

  Q_EMIT PlaylistChanged();

  ScheduleSave();

}

void Playlist::Playing() { SetCurrentIsPaused(false); }

void Playlist::Paused() { SetCurrentIsPaused(true); }

void Playlist::Stopped() { SetCurrentIsPaused(false); }

void Playlist::SetCurrentIsPaused(const bool paused) {

  if (paused == current_is_paused_) return;

  current_is_paused_ = paused;

  if (current_item_index_.isValid()) {
    Q_EMIT dataChanged(index(current_item_index_.row(), 0), index(current_item_index_.row(), ColumnCount - 1));
  }

}

void Playlist::ScheduleSave() {

  if (is_loading_) return;

  ForceScheduleSave();

}

void Playlist::ForceScheduleSave() {

  if (!playlist_backend_) return;

  save_all_ = true;
  save_last_played_ = false;
  save_item_uuids_.clear();
  timer_save_->start();

}

void Playlist::ScheduleSaveLastPlayed() {

  if (is_loading_ || !playlist_backend_) return;

  if (has_unrestored_items()) last_played_changed_before_restored_ = true;

  // A pending full save already writes the last played row, so there is nothing to add.
  if (!save_all_) {
    save_last_played_ = true;
  }

  timer_save_->start();

}

// Saves only the metadata of the item, not the whole playlist.
void Playlist::ScheduleSaveItem(const PlaylistItemPtr &item) {

  if (is_loading_ || !playlist_backend_ || !item) return;

  // A pending full save already covers this row, so there is nothing to add.
  if (!save_all_) {
    save_item_uuids_.insert(item->uuid());
  }

  timer_save_->start();

}

bool Playlist::has_pending_save() const {

  return timer_save_->isActive();

}

// True when there are changes which aren't saved, also when they wait for the playlist to be restored, then the save timer is not active.
bool Playlist::has_unsaved_changes() const {

  return save_all_ || save_last_played_ || !save_item_uuids_.isEmpty() || pending_sort_.has_value();

}

// Saves the changes waiting for the save timer now, used when exiting, since the timer would fire after the playlist backend exited.
// Changes made while restoring are saved when the playlist is restored, wait for RestoreDone() when is_restoring() is true.
// This starts restoring the playlist again when it failed before, so is_restoring() can be true after this.
void Playlist::SavePending() {

  if (!timer_save_->isActive()) return;

  timer_save_->stop();
  Save();

}

void Playlist::Save() {

  if (!playlist_backend_ || is_loading_) return;

  // Saving the playlist replaces the saved items, so saving before the saved items are restored would lose them.
  // The changes are kept pending, and saved when the playlist is restored, unless the restored items are not inserted because the playlist was cleared.
  if (restoring_ && !cancel_restore_) return;

  // Try to restore the saved items again, the changes are kept pending and saved with the restored items.
  if (restore_failed_) {
    StartRestore();
    restore_retry_ = true;
    return;
  }

  ++save_generation_;

  // The items are snapshotted here, on the playlist's own thread, rather than handing the items themselves to the database thread:
  // saving is asynchronous and the model keeps mutating the items (inline tag edits, collection updates, stream metadata) while it runs.

  if (!save_all_) {
    if (save_last_played_) {
      save_last_played_ = false;
      playlist_backend_->SavePlaylistLastPlayedAsync(id_, last_played_row());
    }
    // Only the metadata of specific rows changed, so update those in place instead of rewriting the whole playlist.
    const QSet<QUuid> save_item_uuids = save_item_uuids_;
    save_item_uuids_.clear();
    PlaylistItemSaveDataList items_save_data;
    items_save_data.reserve(save_item_uuids.count());
    for (const QUuid &uuid : save_item_uuids) {
      const PlaylistItemPtr item = items_by_uuid_.value(uuid);
      if (item) items_save_data << item->CreateSaveData();
    }
    if (!items_save_data.isEmpty()) {
      playlist_backend_->SavePlaylistItemsAsync(id_, items_save_data);
    }
    return;
  }

  save_all_ = false;
  save_last_played_ = false;
  save_item_uuids_.clear();

  PlaylistItemSaveDataList items_save_data;
  items_save_data.reserve(items_.count());
  for (int i = 0; i < items_.count(); i++) {
    items_save_data << items_.at(i)->CreateSaveData();
  }
  playlist_backend_->SavePlaylistAsync(id_, items_save_data, last_played_row(), dynamic_playlist_);

}

void Playlist::Restore() {

  if (!playlist_backend_) return;

  beginResetModel();
  items_.clear();
  InvalidateItemRows();
  items_by_uuid_.clear();
  virtual_items_.clear();
  ClearCollectionItems();
  current_virtual_index_ = -1;
  endResetModel();

  StartRestore();

}

void Playlist::StartRestore() {

  restoring_ = true;
  cancel_restore_ = false;
  restore_failed_ = false;
  restore_retry_ = false;
  QFuture<std::optional<PlaylistItemPtrList>> future = QtConcurrent::run([playlist_backend = playlist_backend_, id = id_]() -> std::optional<PlaylistItemPtrList> {
    bool success = false;
    const PlaylistItemPtrList items = playlist_backend->ReadPlaylistItems(id, &success);
    if (!success) return std::nullopt;
    return items;
  });
  QFutureWatcher<std::optional<PlaylistItemPtrList>> *watcher = new QFutureWatcher<std::optional<PlaylistItemPtrList>>(this);
  QObject::connect(watcher, &QFutureWatcher<std::optional<PlaylistItemPtrList>>::finished, this, [this, watcher]() {
    watcher->deleteLater();
    const std::optional<PlaylistItemPtrList> loaded_items = watcher->result();
    if (cancel_restore_ || !loaded_items.has_value() || !PlaylistBackend::HasCueData(loaded_items.value())) {
      ItemsLoaded(loaded_items);
      return;
    }
    // Exiting doesn't wait for the CUE sheets when there is nothing to save, the playlist is then not restored, so the saved items are kept.
    if (file_tasks_cancelled_ && !has_unsaved_changes()) {
      ItemsLoaded(std::nullopt);
      return;
    }
    // The CUE sheets are read in the file threads, since they can be on a slow or unreachable network share.
    // When it's cancelled while it's running, like when the playlist is deleted, it stops at the next item, like the file checks.
    restore_cue_future_ = QtConcurrent::run(FileThreadPool(), [playlist_backend = playlist_backend_](QPromise<PlaylistItemPtrList> &promise, PlaylistItemPtrList items) {
      playlist_backend->RestoreCueData(items, [&promise]() { return promise.isCanceled(); });
      promise.addResult(items);
    }, loaded_items.value());
    QFutureWatcher<PlaylistItemPtrList> *cue_watcher = new QFutureWatcher<PlaylistItemPtrList>(this);
    // When the playlist is cleared, the restore is done without waiting for the CUE step, which can be waiting for a file thread, or reading a CUE sheet on an unreachable share.
    const auto cue_step_done = [this, cue_watcher]() {
      QObject::disconnect(cue_watcher, nullptr, this, nullptr);
      cue_watcher->deleteLater();
      // The future holds the items, which are not kept after they are restored.
      restore_cue_future_ = QFuture<PlaylistItemPtrList>();
      ItemsLoaded(cue_watcher->isCanceled() || cue_watcher->future().resultCount() == 0 ? std::nullopt : std::optional<PlaylistItemPtrList>(cue_watcher->result()));
    };
    QObject::connect(cue_watcher, &QFutureWatcher<PlaylistItemPtrList>::finished, this, cue_step_done);
    QObject::connect(cue_watcher, &QFutureWatcher<PlaylistItemPtrList>::canceled, this, cue_step_done);
    cue_watcher->setFuture(restore_cue_future_);
    // The file threads are shared by the playlists, the CUE step of a deleted playlist is skipped, so the other playlists and exiting don't wait for it.
    QObject::connect(cue_watcher, &QObject::destroyed, cue_watcher, [future = restore_cue_future_]() mutable { future.cancel(); });
  });
  watcher->setFuture(future);

}

void Playlist::ClearCollectionItems() {

  constexpr int collection_items_size = static_cast<int>(sizeof(collection_items_)) / sizeof(collection_items_[0]);
  for (int i = 0; i < collection_items_size; ++i) {
    collection_items_[i].clear();
  }

}

void Playlist::ItemsLoaded(const std::optional<PlaylistItemPtrList> &loaded_items) {

  const QHash<int, Song> changed_songs = std::exchange(songs_changed_while_restoring_, QHash<int, Song>());

  if (cancel_restore_) {
    last_played_changed_before_restored_ = false;
    restoring_ = false;
    Q_EMIT RestoreDone();
    return;
  }

  bool success = loaded_items.has_value();
  PlaylistBackend::Playlist playlist;
  if (success) playlist = playlist_backend_->GetPlaylist(id_, &success);
  if (!success) {
    if (file_tasks_cancelled_) {
      qLog(Debug) << "Restoring playlist" << id_ << "was stopped when exiting";
    }
    else {
      qLog(Error) << "Could not restore playlist" << id_;
    }
    restoring_ = false;
    restore_failed_ = true;
    DropPendingSort();
    // Changes made while restoring were not saved, saving them tries to restore the playlist again, but only once, so it's not tried over and over when the saved items can't be read.
    if (!std::exchange(restore_retry_, false) && has_unsaved_changes()) {
      timer_save_->start();
    }
    Q_EMIT RestoreDone();
    return;
  }

  PlaylistItemPtrList items = *loaded_items;

  // The saved sort state is restored, unless the playlist was sorted after it failed to restore before, then the restored items are sorted the same way.
  if (sort_state_changed_) {
    if (!pending_sort_) pending_sort_ = PendingSort { is_sorted_ ? static_cast<int>(sort_column_) : -1, sort_order_ };
  }
  else {
    is_sorted_ = playlist.sort_column >= 0 && playlist.sort_column < ColumnCount;
    if (is_sorted_) {
      sort_column_ = static_cast<Column>(playlist.sort_column);
      sort_order_ = playlist.sort_order;
    }
    Q_EMIT SortStateChanged(is_sorted_, sort_column_, sort_order_);
  }

  // Backend returns empty elements for collection items which it couldn't match (because they got deleted); we don't need those
  // The source of the item is checked, the song of such an item is empty, also its source.
  // The row of the last played item is moved up by the removed items before it, and it's not kept when the last played item itself was removed, except for a dynamic playlist, where the history ends at the item before it.
  const int saved_last_played_row = playlist.last_played >= 0 && playlist.last_played < items.count() ? playlist.last_played : -1;
  int last_played_row = saved_last_played_row;
  bool items_removed = false;
  int row = 0;
  QMutableListIterator<PlaylistItemPtr> it(items);
  while (it.hasNext()) {
    PlaylistItemPtr item = it.next();

    if (item->source() == Song::Source::Collection && item->EffectiveMetadata().url().isEmpty()) {
      it.remove();
      items_removed = true;
      if (row < saved_last_played_row) {
        --last_played_row;
      }
      else if (row == saved_last_played_row) {
        last_played_row = playlist.dynamic_type == PlaylistGenerator::Type::None ? -1 : last_played_row - 1;
      }
    }
    ++row;
  }

  // The items can have been read from the database before the songs were changed.
  if (!changed_songs.isEmpty()) {
    for (const PlaylistItemPtr &item : std::as_const(items)) {
      UpdateCollectionItem(item, changed_songs);
    }
  }

  // Restoring the playlist should not be undoable, and inserting at the top makes the rows stored in any existing undo commands invalid.
  is_loading_ = true;
  InsertItemsWithoutUndo(items, 0);
  is_loading_ = false;
  undo_stack_->clear();
  restoring_ = false;

  const bool last_played_changed = std::exchange(last_played_changed_before_restored_, false);
  const QPersistentModelIndex new_last_played_item_index = last_played_item_index_;
  last_played_item_index_ = last_played_row == -1 ? QModelIndex() : index(last_played_row);

  // The removed items are removed from the saved playlist too, otherwise they're removed again every time the playlist is restored.
  if (items_removed) {
    ForceScheduleSave();
  }
  // Changes made while restoring were not saved, save them with the restored items.
  else if (save_all_ || save_last_played_ || !save_item_uuids_.isEmpty()) {
    timer_save_->start();
  }

  // A dynamic playlist turned on while restoring, like after the first restore failed, is kept, it's saved with the restored items.
  if (playlist.dynamic_type == PlaylistGenerator::Type::Query && !dynamic_playlist_) {
    PlaylistGeneratorPtr gen = PlaylistGenerator::Create(playlist.dynamic_type);
    if (gen) {

      SharedPtr<CollectionBackend> backend = nullptr;
      if (playlist.dynamic_backend == collection_backend_->songs_table()) backend = collection_backend_;

      if (backend) {
        gen->set_collection_backend(collection_backend_);
        gen->Load(playlist.dynamic_data);
        TurnOnDynamicPlaylist(gen);
      }

    }
  }

  if (last_played_changed) {
    if (!dynamic_playlist_) {
      last_played_item_index_ = new_last_played_item_index;
    }
    // The history of a dynamic playlist ends at the last played item, so the item is moved to the end of the saved history, otherwise the restored items before it are history too, and removed.
    else if (new_last_played_item_index.isValid()) {
      MoveItemWithoutUndo(new_last_played_item_index.row(), dynamic_history_length());
      last_played_item_index_ = new_last_played_item_index;
    }
  }

  // The history of a dynamic playlist is restored now, so it's not sorted.
  if (const std::optional<PendingSort> pending_sort = std::exchange(pending_sort_, std::nullopt)) {
    sort(pending_sort->column, pending_sort->order);
  }

  Q_EMIT RestoreFinished();

  Settings s;
  s.beginGroup(PlaylistSettings::kSettingsGroup);
  bool greyout = s.value(PlaylistSettings::kGreyoutSongsStartup, PlaylistSettings::kDefaultGreyoutSongsStartup).toBool();
  s.endGroup();

  // Should we gray out deleted songs asynchronously on startup?
  if (greyout) {
    InvalidateDeletedSongs();
  }

  LoadMissingMetadata(items);

  Q_EMIT RestoreDone();

}

// Removes items with given indices from the playlist. This operation is not undoable.
void Playlist::RemoveItemsWithoutUndo(const QList<int> &indicesIn) {

  QList<int> rows = indicesIn;
  std::sort(rows.begin(), rows.end());
  rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
  rows.removeIf([this](const int row) { return row < 0 || row >= items_.count(); });

  const int old_dynamic_future_length = dynamic_future_length();

  RemoveRowsWithoutUndo(rows);

  // The rows stored in the undo commands are no longer valid.
  undo_stack_->clear();

  FillEmptyDynamicFuture(old_dynamic_future_length);

  // Reset the item to be played after the queued, it is the safer behavior, if we are not on a dynamic playlist
  if (!dynamic_playlist_) next_song_after_queued_ = -1;

}

bool Playlist::removeRows(const int row, const int count, const QModelIndex &parent) {

  Q_UNUSED(parent);

  if (count <= 0) {
    return true;
  }

  if (row < 0 || row >= items_.size() || row + count > items_.size()) {
    return false;
  }

  const int old_dynamic_future_length = dynamic_future_length();

  if (count > kUndoItemLimit) {
    // Too big to keep in the undo stack. Also clear the stack because it might have been invalidated.
    RemoveItemsWithoutUndo(row, count);
    ClearUndoStackAfterRemoval();
  }
  else {
    undo_stack_->push(new PlaylistUndoCommandRemoveItems(this, row, count));
  }

  FillEmptyDynamicFuture(old_dynamic_future_length);

  return true;

}

bool Playlist::removeRows(const QList<int> &rows) {

  QList<int> sorted_rows = rows;
  std::sort(sorted_rows.begin(), sorted_rows.end());
  sorted_rows.erase(std::unique(sorted_rows.begin(), sorted_rows.end()), sorted_rows.end());

  if (sorted_rows.isEmpty() || sorted_rows.first() < 0 || sorted_rows.last() >= items_.count()) {
    return false;
  }

  const int old_dynamic_future_length = dynamic_future_length();

  if (sorted_rows.count() > kUndoItemLimit) {
    // Too big to keep in the undo stack. Also clear the stack because it might have been invalidated.
    RemoveRowsWithoutUndo(sorted_rows);
    ClearUndoStackAfterRemoval();
  }
  else {
    undo_stack_->push(new PlaylistUndoCommandRemoveItems(this, sorted_rows));
  }

  FillEmptyDynamicFuture(old_dynamic_future_length);

  return true;

}

void Playlist::ClearUndoStackAfterRemoval() {

  // The undo step for rows removed in several parts is still open, so the stack is cleared when it ends.
  if (remove_items_undo_step_depth_ > 0) {
    clear_undo_stack_ = true;
  }
  else {
    undo_stack_->clear();
  }

}

// Rows removed in several parts, like the ranges of a selection, are undone as one step, the parts are removed between these calls.
void Playlist::BeginRemoveItemsUndoStep(const int count) {

  undo_stack_->beginMacro(QObject::tr("remove %n songs", "", count));
  ++remove_items_undo_step_depth_;

}

void Playlist::EndRemoveItemsUndoStep() {

  --remove_items_undo_step_depth_;
  undo_stack_->endMacro();

  if (remove_items_undo_step_depth_ == 0 && clear_undo_stack_) {
    clear_undo_stack_ = false;
    undo_stack_->clear();
  }

}

PlaylistItemPtrList Playlist::RemoveRowsWithoutUndo(const QList<int> &rows) {

  if (rows.isEmpty() || rows.first() < 0 || rows.last() >= items_.count()) {
    return PlaylistItemPtrList();
  }

  // Consecutive rows are removed as one range.
  if (rows.last() - rows.first() + 1 == rows.count()) {
    return RemoveItemsWithoutUndo(rows.first(), static_cast<int>(rows.count()));
  }

  // Keep the metadata of the current item if it's removed, so the next track on the same album can still be found.
  if (current_item_index_.isValid() && std::binary_search(rows.begin(), rows.end(), current_item_index_.row())) {
    removed_current_item_metadata_ = current_item_metadata();
    removed_current_item_uuid_ = current_uuid();
    // The song keeps playing, so playback still stops after it.
    if (stop_after_playing_song()) stop_after_playing_song_ = true;
  }

  if (std::binary_search(rows.begin(), rows.end(), last_played_row())) {
    removed_last_played_item_uuids_ << items_[last_played_row()]->uuid();
    // The history of a dynamic playlist ends at the last played item, so when it's removed, the history ends at the item before it which is not removed.
    if (dynamic_playlist_) {
      int new_last_played_row = last_played_row() - 1;
      while (new_last_played_row >= 0 && std::binary_search(rows.begin(), rows.end(), new_last_played_row)) --new_last_played_row;
      last_played_item_index_ = new_last_played_row >= 0 ? index(new_last_played_row) : QModelIndex();
    }
  }

  // Removing each part separately moves all the items after it, and updates the views and the play order, for each part.
  Q_EMIT layoutAboutToBeChanged();

  // The new row of each row, -1 for the removed rows.
  QList<int> new_rows(items_.count(), -1);
  PlaylistItemPtrList items;
  items.reserve(rows.count());
  PlaylistItemPtrList remaining_items;
  remaining_items.reserve(items_.count() - rows.count());
  qsizetype next_removed_row = 0;
  for (int row = 0; row < items_.count(); ++row) {
    if (next_removed_row < rows.count() && rows[next_removed_row] == row) {
      items << items_[row];
      ++next_removed_row;
    }
    else {
      new_rows[row] = static_cast<int>(remaining_items.count());
      remaining_items << items_[row];
    }
  }
  items_ = remaining_items;
  InvalidateItemRows();

  QList<QUuid> signal_track_ids;
  for (const PlaylistItemPtr &item : std::as_const(items)) {
    items_by_uuid_.remove(item->uuid());
    const int id = item->EffectiveMetadata().id();
    const int source_id = item->EffectiveMetadata().source_id();
    if (id != -1 && collection_items_[source_id].contains(id, item)) {
      collection_items_[source_id].remove(id, item);
    }
    if (item->signal()) {
      signal_track_ids << item->uuid();
    }
  }

  // The indexes of the removed rows become invalid.
  const QModelIndexList indexes = persistentIndexList();
  for (const QModelIndex &idx : indexes) {
    const int new_row = new_rows[idx.row()];
    changePersistentIndex(idx, new_row == -1 ? QModelIndex() : index(new_row, idx.column(), idx.parent()));
  }

  // Count the removed virtual items up to and including the current virtual index, so the position in the shuffle order can be kept.
  int removed_up_to_current_virtual_index = 0;
  for (int i = 0; i <= current_virtual_index_ && i < virtual_items_.count(); ++i) {
    if (new_rows[virtual_items_[i]] == -1) {
      ++removed_up_to_current_virtual_index;
    }
  }

  // Update virtual items
  virtual_items_.removeIf([&new_rows](const int virtual_item) { return new_rows[virtual_item] == -1; });
  for (int &virtual_item : virtual_items_) {
    virtual_item = new_rows[virtual_item];
  }

  Q_EMIT layoutChanged();

  Q_ASSERT(items_.count() == virtual_items_.count());

  // Update current virtual index
  if (current_item_index_.isValid()) {
    current_virtual_index_ = static_cast<int>(virtual_items_.indexOf(current_item_index_.row()));
  }
  else {
    current_virtual_index_ -= removed_up_to_current_virtual_index;
  }

  if (!signal_track_ids.isEmpty()) {
    Q_EMIT PlaylistItemsRemoved(id_, signal_track_ids);
  }

  // PlaylistChanged is emitted when rows are removed, but not for a layout change.
  Q_EMIT PlaylistChanged();

  ScheduleSave();

  return items;

}

void Playlist::InsertRowsWithoutUndo(const QList<int> &rows, const PlaylistItemPtrList &items) {

  if (rows.isEmpty() || rows.count() != items.count() || rows.first() < 0 || rows.last() >= items_.count() + rows.count()) {
    return;
  }

  // Consecutive rows are inserted as one range.
  if (rows.last() - rows.first() + 1 == rows.count()) {
    InsertItemsWithoutUndo(items, rows.first());
    return;
  }

  Q_EMIT layoutAboutToBeChanged();

  // The new row of each existing row.
  QList<int> new_rows;
  new_rows.reserve(items_.count());
  PlaylistItemPtrList new_items;
  new_items.reserve(items_.count() + items.count());
  qsizetype next_inserted_row = 0;
  qsizetype old_row = 0;
  for (int row = 0; row < items_.count() + items.count(); ++row) {
    if (next_inserted_row < rows.count() && rows[next_inserted_row] == row) {
      new_items << items[next_inserted_row++];
    }
    else {
      new_rows << row;
      new_items << items_[old_row++];
    }
  }
  const int old_count = static_cast<int>(items_.count());
  items_ = new_items;
  InvalidateItemRows();

  bool has_generated_uuids = false;
  // The inserted items to signal, with the track after which they are inserted, for each part.
  QList<std::pair<QUuid, QList<QUuid>>> signal_track_ids;
  int part_first_row = -1;
  int signal_part_first_row = -1;
  for (qsizetype i = 0; i < items.count(); ++i) {
    const PlaylistItemPtr &item = items[i];
    if (i == 0 || rows[i] != rows[i - 1] + 1) {
      part_first_row = rows[i];
    }
    items_by_uuid_.insert(item->uuid(), item);

    if (Song::IsLinkedCollectionSource(item->source())) {
      const int id = item->EffectiveMetadata().id();
      if (id != -1) {
        collection_items_[item->EffectiveMetadata().source_id()].insert(id, item);
      }
    }

    if (item->uuid_generated()) {
      has_generated_uuids = true;
    }
    if (item->signal()) {
      if (signal_part_first_row != part_first_row) {
        signal_track_ids << std::make_pair(part_first_row > 0 ? items_[part_first_row - 1]->uuid() : QUuid(), QList<QUuid>());
        signal_part_first_row = part_first_row;
      }
      signal_track_ids.last().second << item->uuid();
      item->set_signal(false);
    }
  }

  const QModelIndexList indexes = persistentIndexList();
  for (const QModelIndex &idx : indexes) {
    changePersistentIndex(idx, index(new_rows[idx.row()], idx.column(), idx.parent()));
  }

  // Update virtual items
  for (int &virtual_item : virtual_items_) {
    virtual_item = new_rows[virtual_item];
  }
  const PlaylistSequence::ShuffleMode shuffle_mode = ShuffleMode();
  if (shuffle_mode == PlaylistSequence::ShuffleMode::All || shuffle_mode == PlaylistSequence::ShuffleMode::InsideAlbum) {
    MergeShuffledVirtualItems(rows);
  }
  else if (shuffle_mode == PlaylistSequence::ShuffleMode::Albums || shuffle_mode == PlaylistSequence::ShuffleMode::Grouping) {
    // These are reshuffled below, the new items are added after the played items.
    virtual_items_ << rows;
  }
  else {
    // With shuffle off the virtual items are in order, so the new items go to the same positions.
    QList<int> merged_virtual_items;
    merged_virtual_items.reserve(virtual_items_.count() + rows.count());
    std::merge(virtual_items_.cbegin(), virtual_items_.cend(), rows.cbegin(), rows.cend(), std::back_inserter(merged_virtual_items));
    virtual_items_ = merged_virtual_items;
  }

  Q_EMIT layoutChanged();

  Q_ASSERT(items_.count() == virtual_items_.count());

  // Update current virtual index
  if (current_item_index_.isValid()) {
    current_virtual_index_ = static_cast<int>(virtual_items_.indexOf(current_item_index_.row()));
  }
  else if (shuffle_mode == PlaylistSequence::ShuffleMode::Off && current_virtual_index_ >= 0) {
    current_virtual_index_ = current_virtual_index_ < old_count ? new_rows[current_virtual_index_] : current_virtual_index_ + static_cast<int>(rows.count());
  }
  RestorePositionOfRemovedCurrentItem(rows);
  RestoreRemovedLastPlayedItem(rows);

  for (const std::pair<QUuid, QList<QUuid>> &part : std::as_const(signal_track_ids)) {
    Q_EMIT PlaylistItemsAdded(id_, part.second, part.first);
  }

  if (shuffle_mode == PlaylistSequence::ShuffleMode::Albums || shuffle_mode == PlaylistSequence::ShuffleMode::Grouping) {
    ReshuffleIndicesAfterInsert();
  }

  // PlaylistChanged is emitted when rows are inserted, but not for a layout change.
  Q_EMIT PlaylistChanged();

  if (has_generated_uuids) {
    ForceScheduleSave();
  }
  else {
    ScheduleSave();
  }

}

PlaylistItemPtrList Playlist::RemoveItemsWithoutUndo(const int row, const int count) {

  if (count <= 0 || row < 0 || row >= items_.size() || row + count > items_.size()) {
    return PlaylistItemPtrList();
  }

  // Keep the metadata of the current item if it's removed, so the next track on the same album can still be found.
  if (current_item_index_.isValid() && current_item_index_.row() >= row && current_item_index_.row() < row + count) {
    removed_current_item_metadata_ = current_item_metadata();
    removed_current_item_uuid_ = current_uuid();
    // The song keeps playing, so playback still stops after it.
    if (stop_after_playing_song()) stop_after_playing_song_ = true;
  }

  if (last_played_row() >= row && last_played_row() < row + count) {
    removed_last_played_item_uuids_ << items_[last_played_row()]->uuid();
    // The history of a dynamic playlist ends at the last played item, so when it's removed, the history ends at the item before it.
    if (dynamic_playlist_) {
      last_played_item_index_ = row > 0 ? index(row - 1) : QModelIndex();
    }
  }

  // Remove items
  // The range is taken out at once, taking the items one at a time moves all the items after them for each item.
  beginRemoveRows(QModelIndex(), row, row + count - 1);
  const PlaylistItemPtrList items = items_.mid(row, count);
  items_.remove(row, count);
  InvalidateItemRows();
  QList<QUuid> signal_track_ids;
  for (const PlaylistItemPtr &item : items) {
    items_by_uuid_.remove(item->uuid());
    const int id = item->EffectiveMetadata().id();
    const int source_id = item->EffectiveMetadata().source_id();
    if (id != -1 && collection_items_[source_id].contains(id, item)) {
      collection_items_[source_id].remove(id, item);
    }
    if (item->signal()) {
      signal_track_ids << item->uuid();
    }
  }

  // Count the removed virtual items up to and including the current virtual index, so the position in the shuffle order can be kept.
  int removed_up_to_current_virtual_index = 0;
  for (int i = 0; i <= current_virtual_index_ && i < virtual_items_.count(); ++i) {
    if (virtual_items_[i] >= row && virtual_items_[i] < row + count) {
      ++removed_up_to_current_virtual_index;
    }
  }

  // Update virtual items
  virtual_items_.removeIf([row, count](const int virtual_item) { return virtual_item >= row && virtual_item < row + count; });
  for (int &virtual_item : virtual_items_) {
    if (virtual_item >= row + count) virtual_item -= count;
  }

  endRemoveRows();

  Q_ASSERT(items_.count() == virtual_items_.count());

  // Update current virtual index
  if (current_item_index_.isValid()) {
    current_virtual_index_ = static_cast<int>(virtual_items_.indexOf(current_item_index_.row()));
  }
  else {
    // Keep the position in the play order, so the next track is the one after the removed current track.
    // Without shuffle the play order is the row order, so when the current track is removed, this is the row before the removed rows, and removing other rows after it only moves it with the rows.
    current_virtual_index_ -= removed_up_to_current_virtual_index;
  }

  if (!signal_track_ids.isEmpty()) {
    Q_EMIT PlaylistItemsRemoved(id_, signal_track_ids);
  }

  // Reset the item to be played after the queued, it is the safer behavior, if we are not on a dynamic playlist
  if (!dynamic_playlist_) next_song_after_queued_ = -1;

  ScheduleSave();

  return items;

}

bool Playlist::RemoveItemWithSignal(PlaylistItemPtr item) {

  item->set_signal(true);
  return removeRows(static_cast<int>(items_.indexOf(item)), 1);

}

void Playlist::StopAfter(const int row) {

  stop_after_playing_song_ = false;

  const QModelIndex old_stop_after = stop_after_;

  if ((stop_after_.isValid() && stop_after_.row() == row) || row == -1) {
    stop_after_ = QModelIndex();
  }
  else {
    stop_after_ = index(row, 0);
  }

  if (old_stop_after.isValid()) {
    Q_EMIT dataChanged(old_stop_after, old_stop_after.sibling(old_stop_after.row(), ColumnCount - 1));
  }
  if (stop_after_.isValid()) {
    Q_EMIT dataChanged(stop_after_, stop_after_.sibling(stop_after_.row(), ColumnCount - 1));
  }

}

void Playlist::ClearStreamMetadata() {

  if (!current_item() || !current_item_index_.isValid()) return;

  const Song old_metadata = current_item()->EffectiveMetadata();
  current_item()->ClearStreamMetadata();
  const Song &new_metadata = current_item()->EffectiveMetadata();

  RowDataChanged(current_row(), ChangedColumns(old_metadata, new_metadata));

  if (old_metadata.length_nanosec() != new_metadata.length_nanosec()) {
    UpdateScrobblePoint();
  }

}

void Playlist::SetStopAfterPlayingSong(const bool stop_after) {

  // It's only used while the playing song has no row, a row marked to stop after is kept for when it's played.
  stop_after_playing_song_ = stop_after;

}

bool Playlist::stop_after_current() const {

  if (RepeatMode() == PlaylistSequence::RepeatMode::OneByOne) {
    return true;
  }

  return stop_after_playing_song();

}

bool Playlist::stop_after_playing_song() const {

  if (current_item_index_.isValid()) {
    return stop_after_.isValid() && stop_after_.row() == current_item_index_.row();
  }

  return stop_after_playing_song_;

}

PlaylistItemPtr Playlist::current_item() const {

  // QList[] runs in constant time, so no need to cache current_item
  if (current_item_index_.isValid() && current_item_index_.row() < items_.length()) {
    return items_[current_item_index_.row()];
  }

  return PlaylistItemPtr();

}

QUuid Playlist::current_uuid() const {

  const PlaylistItemPtr item = current_item();
  return item ? item->uuid() : QUuid();

}

PlaylistItem::Options Playlist::current_item_options() const {
  if (!current_item()) return PlaylistItem::Option::Default;
  return current_item()->options();
}

Song Playlist::current_item_metadata() const {
  if (!current_item()) return Song();
  return current_item()->EffectiveMetadata();
}

const PlaylistItemPtr Playlist::ItemByUuId(const QUuid &uuid) const {

  if (!items_by_uuid_.contains(uuid)) {
    return PlaylistItemPtr();
  }
  return items_by_uuid_.value(uuid);

}

int Playlist::IndexByUuId(const QUuid &uuid) const {

  const PlaylistItemPtr item = items_by_uuid_.value(uuid);
  if (!item) return -1;

  return static_cast<int>(items_.indexOf(item));

}

void Playlist::Clear() {

  const bool unrestored = has_unrestored_items();

  // If loading songs from session restore async, don't insert them
  cancel_restore_ = true;
  restore_cue_future_.cancel();
  restore_failed_ = false;
  DropPendingSort();

  // The saved sort state is not restored either, so replace it, otherwise the playlist would be sorted by it the next time it's restored.
  if (unrestored && playlist_backend_) {
    playlist_backend_->SavePlaylistSortAsync(id_, is_sorted_ ? static_cast<int>(sort_column_) : -1, sort_order_);
  }

  // URLs and smart playlists still being loaded are not inserted in the cleared playlist.
  Q_EMIT PendingInsertsCancelled();

  const int count = static_cast<int>(items_.count());

  if (count > kUndoItemLimit) {
    // Too big to keep in the undo stack. Also clear the stack because it might have been invalidated.
    RemoveItemsWithoutUndo(0, count);
    undo_stack_->clear();
  }
  else if (count > 0) {
    undo_stack_->push(new PlaylistUndoCommandRemoveItems(this, 0, count));
  }

  TurnOffDynamicPlaylist();

  ScheduleSave();

}

void Playlist::RepopulateDynamicPlaylist() {

  if (!dynamic_playlist_) return;

  RemoveItemsNotInQueue();
  InsertSmartPlaylist(dynamic_playlist_);

}

// Fills the future of a dynamic playlist again when all the items left to play were removed, or moved to the history.
void Playlist::FillEmptyDynamicFuture(const int old_future_length) {

  // Items are normally added when the next item is started, but now there is no next item.
  // When all items were removed, also the history, the playlist is left empty.
  if (!dynamic_playlist_ || old_future_length == 0 || dynamic_future_length() > 0 || items_.isEmpty()) return;

  const int count = dynamic_playlist_->GetDynamicFuture() - dynamic_items_pending_;
  if (count > 0) {
    InsertDynamicItems(count);
  }

}

void Playlist::ExpandDynamicPlaylist() {

  if (!dynamic_playlist_) return;

  InsertDynamicItems(5);

}

void Playlist::RemoveItemsNotInQueue() {

  bool items_removed = false;

  if (queue_->is_empty() && !current_item_index_.isValid()) {
    items_removed = !RemoveItemsWithoutUndo(0, static_cast<int>(items_.count())).isEmpty();
  }
  else {
    int start = 0;
    while (start < rowCount()) {
      // Find a place to start - first row that isn't in the queue
      if (queue_->ContainsSourceRow(start) || current_row() == start) {
        ++start;
        continue;
      }

      // Figure out how many rows to remove - keep going until we find a row that is in the queue
      int count = 1;
      while (start + count < rowCount() && !queue_->ContainsSourceRow(start + count) && current_row() != start + count) {
        ++count;
      }

      RemoveItemsWithoutUndo(start, count);
      items_removed = true;
      ++start;
    }
  }

  // The items are removed without undo, so the rows stored in the undo commands are no longer valid.
  // If nothing was removed, the undo commands are still valid.
  if (items_removed) {
    undo_stack_->clear();
  }

}

void Playlist::ReloadItems(const QList<int> &rows) {

  for (const int row : rows) {
    PlaylistItemPtr item = item_at(row);
    const QPersistentModelIndex idx = index(row, 0);
    if (idx.isValid()) {
      ReloadItem(idx, item);
    }
  }

}

void Playlist::Shuffle() {

  // There is nothing to undo, and an undo command would remove the commands which can be redone.
  if (items_.isEmpty()) return;

  PlaylistItemPtrList new_items(items_);

  qsizetype begin = 0;
  qsizetype end = new_items.count();
  if (dynamic_playlist_) {
    // Keep the history and the current track fixed, also when stopped; only shuffle the future region (mirrors sort()).
    begin = dynamic_history_length();
  }
  else if (current_item_index_.isValid()) {
    if (new_items[0] != new_items[current_item_index_.row()]) {
      std::swap(new_items[0], new_items[current_item_index_.row()]);
    }
    begin = 1;
  }
  else if (is_stopped_at_last_played()) {
    // Playback continues from the last played song when stopped, so it's first like the current song, otherwise the songs shuffled before it would not be played.
    std::swap(new_items[0], new_items[last_played_item_index_.row()]);
    begin = 1;
  }
  else if (!removed_current_item_uuid_.isNull() && ShuffleMode() == PlaylistSequence::ShuffleMode::Off && !new_items.isEmpty()) {
    // The playing song was removed, the position is before the song which is played next, which is kept when the rows are reordered, so it's first.
    // Without a next song, the position is after the last song, which is kept last, so there is still no next song.
    const qsizetype next_row = current_virtual_index_ + 1;
    if (next_row >= 0 && next_row < new_items.count()) {
      std::swap(new_items[0], new_items[next_row]);
      begin = 1;
    }
    else {
      end = new_items.count() - 1;
    }
  }

  static std::mt19937 rng{std::random_device{}()};
  if (begin < end) {
    std::shuffle(new_items.begin() + begin, new_items.begin() + end, rng);
  }

  undo_stack_->push(new PlaylistUndoCommandShuffleItems(this, new_items));

}

namespace {

bool AlbumShuffleComparator(const QHash<QString, int> &album_key_positions, const QHash<int, QString> &album_keys, const int left, const int right) {

  const int left_pos = album_key_positions[album_keys[left]];
  const int right_pos = album_key_positions[album_keys[right]];

  if (left_pos == right_pos) return left < right;
  return left_pos < right_pos;

}

}  // namespace

void Playlist::ReshuffleIndices() {

  const PlaylistSequence::ShuffleMode shuffle_mode = ShuffleMode();
  bool keep_position = false;

  // First, cancel the replay position
  next_song_after_queued_ = -1;

  switch (shuffle_mode) {
    case PlaylistSequence::ShuffleMode::Off:{
      // No shuffling - sort the virtual item list normally.
      // When it's already sorted, like when a dynamic playlist is turned off, the position of a removed current item is still right.
      keep_position = std::is_sorted(virtual_items_.constBegin(), virtual_items_.constEnd());
      if (!keep_position) std::sort(virtual_items_.begin(), virtual_items_.end());
      break;
    }

    case PlaylistSequence::ShuffleMode::All:
    case PlaylistSequence::ShuffleMode::InsideAlbum:{
      std::random_device rd;
      std::shuffle(virtual_items_.begin(), virtual_items_.end(), std::mt19937(rd()));
      // Put the current track first, so the rest of the playlist follows it in the new order, instead of the tracks before its random position being skipped.
      if (current_item_index_.isValid()) {
        const qsizetype current_index = virtual_items_.indexOf(current_item_index_.row());
        if (current_index > 0) {
          virtual_items_.move(current_index, 0);
        }
      }
      break;
    }

    case PlaylistSequence::ShuffleMode::Albums:{
      QHash<int, QString> album_keys;  // real index -> key
      QSet<QString> album_key_set;     // unique keys

      // Find all the unique albums in the playlist
      for (QList<int>::const_iterator it = virtual_items_.constBegin(); it != virtual_items_.constEnd(); ++it) {
        const int index = *it;
        const QString key = items_[index]->EffectiveMetadata().AlbumKey();
        album_keys[index] = key;
        album_key_set << key;
      }

      // Shuffle them
      static std::mt19937 rng{std::random_device{}()};
      QStringList shuffled_album_keys = album_key_set.values();
      std::shuffle(shuffled_album_keys.begin(), shuffled_album_keys.end(), rng);

      // If the user is currently playing a song, force its album to be first
      // Also check last_played_row() for cases where current_row() hasn't been set yet (e.g., on app startup)
      int reference_row = current_row();
      if (reference_row == -1 && last_played_row() != -1) {
        reference_row = last_played_row();
      }
      if (reference_row != -1) {
        const QString key = items_[reference_row]->EffectiveMetadata().AlbumKey();
        const qint64 pos = shuffled_album_keys.indexOf(key);
        if (pos >= 1) {
          std::swap(shuffled_album_keys[0], shuffled_album_keys[pos]);
        }
      }

      // Create album key -> position mapping for fast lookup
      QHash<QString, int> album_key_positions;
      for (int i = 0; i < shuffled_album_keys.count(); ++i) {
        album_key_positions[shuffled_album_keys[i]] = i;
      }

      // Sort the virtual items : use AlbumShuffleComparator with a cheap-to-copy lambda comparator
      std::stable_sort(virtual_items_.begin(), virtual_items_.end(), [&album_key_positions, &album_keys](const int lhs, const int rhs) {
        return AlbumShuffleComparator(album_key_positions, album_keys, lhs, rhs);
      });

      break;
    }
    case PlaylistSequence::ShuffleMode::Grouping:{
      QHash<int, QString> grouping_keys;  // real index -> key
      QSet<QString> grouping_key_set;    // unique keys

      // Find all the unique grouping keys in the playlist
      for (QList<int>::const_iterator it = virtual_items_.constBegin(); it != virtual_items_.constEnd(); ++it) {
        const int index = *it;
        const QString key = items_[index]->EffectiveMetadata().GroupingKey();
        grouping_keys[index] = key;
        grouping_key_set << key;
      }

      // Shuffle them
      static std::mt19937 rng{std::random_device{}()};
      QStringList shuffled_grouping_keys = grouping_key_set.values();
      std::shuffle(shuffled_grouping_keys.begin(), shuffled_grouping_keys.end(), rng);

      // If the user is currently playing a song, force its grouping list to be first
      // Also check last_played_row() for cases where current_row() hasn't been set yet (e.g., on app startup)
      int reference_row = current_row();
      if (reference_row == -1 && last_played_row() != -1) {
        reference_row = last_played_row();
      }
      if (reference_row != -1) {
        const QString key = items_[reference_row]->EffectiveMetadata().GroupingKey();
        const qint64 pos = shuffled_grouping_keys.indexOf(key);
        if (pos >= 1) {
          std::swap(shuffled_grouping_keys[0], shuffled_grouping_keys[pos]);
        }
      }

      // Create grouping key -> position mapping for fast lookup
      QHash<QString, int> grouping_key_positions;
      for (int i = 0; i < shuffled_grouping_keys.count(); ++i) {
        grouping_key_positions[shuffled_grouping_keys[i]] = i;
      }

      // Sort the virtual items: use AlbumShuffleComparator as a grouping-key comparator with a cheap-to-copy lambda
      std::stable_sort(virtual_items_.begin(), virtual_items_.end(), [&grouping_key_positions, &grouping_keys](const int lhs, const int rhs) {
        return AlbumShuffleComparator(grouping_key_positions, grouping_keys, lhs, rhs);
      });
      break;
    }
  }

  // Update current virtual index
  if (current_item_index_.isValid()) {
    current_virtual_index_ = static_cast<int>(virtual_items_.indexOf(current_item_index_.row()));
  }
  else if (!keep_position) {
    current_virtual_index_ = -1;
  }

}

void Playlist::set_sequence(PlaylistSequence *v) {

  playlist_sequence_ = v;
  QObject::connect(v, &PlaylistSequence::ShuffleModeChanged, this, &Playlist::ShuffleModeChanged);

  ShuffleModeChanged(ShuffleMode());

}

PlaylistFilter *Playlist::filter() const { return filter_; }

SongList Playlist::GetAllSongs() const {

  SongList songs;
  songs.reserve(items_.count());
  for (int i = 0; i < items_.count(); ++i) {
    const PlaylistItemPtr item = items_.at(i);
    songs << item->OriginalMetadata();
  }
  return songs;

}

PlaylistItemPtrList Playlist::GetAllItems() const { return items_; }

quint64 Playlist::GetTotalLength() const {

  quint64 total_length = 0;
  for (int i = 0; i < items_.count(); ++i) {
    const PlaylistItemPtr item = items_.at(i);
    const qint64 length = item->EffectiveMetadata().length_nanosec();
    if (length > 0) total_length += length;
  }

  return total_length;

}

PlaylistItemPtrList Playlist::collection_items(const Song::Source source, const int song_id) const {
  return collection_items_[static_cast<int>(source)].values(song_id);
}

void Playlist::TracksAboutToBeDequeued(const int begin) {

  // The queue positions of the tracks after the removed ones change too.
  dequeue_changed_rows_ = QueuedRows(begin);

}

void Playlist::TracksDequeued() {

  const QList<int> rows = dequeue_changed_rows_;
  dequeue_changed_rows_.clear();
  UpdateQueuePositions(rows);

}

void Playlist::TracksEnqueued(const QModelIndex &parent_idx, const int begin, const int end) {

  Q_UNUSED(parent_idx)
  Q_UNUSED(end)

  // The queue positions of the tracks after the inserted ones changed too.
  UpdateQueuePositions(QueuedRows(begin));

}

void Playlist::QueueLayoutChanged() {

  UpdateQueuePositions(QueuedRows(0));

}

QList<int> Playlist::QueuedRows(const int begin) const {

  QList<int> rows;
  rows.reserve(queue_->rowCount() - begin);
  for (int i = begin; i < queue_->rowCount(); ++i) {
    const QModelIndex idx = queue_->mapToSource(queue_->index(i, 0));
    // The track can have been removed from the playlist.
    if (idx.isValid()) rows << idx.row();
  }

  return rows;

}

void Playlist::UpdateQueuePositions(QList<int> rows) {

  // The queued rows are not contiguous or in order in the playlist, so sort them, and update the rows next to each other together.
  std::sort(rows.begin(), rows.end());

  const int column = static_cast<int>(Column::Title);
  qsizetype i = 0;
  while (i < rows.count()) {
    const int first = rows[i];
    int last = first;
    ++i;
    while (i < rows.count() && rows[i] <= last + 1) {
      last = rows[i];
      ++i;
    }
    Q_EMIT dataChanged(index(first, column), index(last, column), QList<int>() << Role_QueuePosition);
  }

  Q_EMIT QueueChanged();

}

Playlist::Columns Playlist::ChangedColumns(const Song &metadata1, const Song &metadata2) {

  Columns columns;

  if (metadata1.title() != metadata2.title()) {
    columns << Column::Title;
  }
  if (metadata1.titlesort() != metadata2.titlesort()) {
    columns << Column::TitleSort;
  }
  if (metadata1.artist() != metadata2.artist()) {
    columns << Column::Artist;
  }
  if (metadata1.artistsort() != metadata2.artistsort()) {
    columns << Column::ArtistSort;
  }
  if (metadata1.album() != metadata2.album()) {
    columns << Column::Album;
  }
  if (metadata1.albumsort() != metadata2.albumsort()) {
    columns << Column::AlbumSort;
  }
  // The column shows the album artist of compilations only, and the filter can use the compilation state.
  if (metadata1.playlist_effective_albumartist() != metadata2.playlist_effective_albumartist() || metadata1.is_compilation() != metadata2.is_compilation()) {
    columns << Column::AlbumArtist;
  }
  if (metadata1.albumartistsort() != metadata2.albumartistsort()) {
    columns << Column::AlbumArtistSort;
  }
  if (metadata1.performer() != metadata2.performer()) {
    columns << Column::Performer;
  }
  if (metadata1.performersort() != metadata2.performersort()) {
    columns << Column::PerformerSort;
  }
  if (metadata1.composer() != metadata2.composer()) {
    columns << Column::Composer;
  }
  if (metadata1.composersort() != metadata2.composersort()) {
    columns << Column::ComposerSort;
  }
  if (metadata1.year() != metadata2.year()) {
    columns << Column::Year;
  }
  // The column shows the year when there is no original year.
  if (metadata1.effective_originalyear() != metadata2.effective_originalyear()) {
    columns << Column::OriginalYear;
  }
  if (metadata1.track() != metadata2.track()) {
    columns << Column::Track;
  }
  if (metadata1.disc() != metadata2.disc()) {
    columns << Column::Disc;
  }
  if (metadata1.length_nanosec() != metadata2.length_nanosec()) {
    columns << Column::Length;
  }
  if (metadata1.genre() != metadata2.genre()) {
    columns << Column::Genre;
  }
  if (metadata1.samplerate() != metadata2.samplerate()) {
    columns << Column::Samplerate;
  }
  if (metadata1.bitdepth() != metadata2.bitdepth()) {
    columns << Column::Bitdepth;
  }
  if (metadata1.bitrate() != metadata2.bitrate()) {
    columns << Column::Bitrate;
  }
  if (metadata1.effective_url() != metadata2.effective_url()) {
    qLog(Debug) << "URL is changed for" << metadata1.PrettyTitleWithArtist();
    columns << Column::URL;
    columns << Column::BaseFilename;
  }
  if (metadata1.filesize() != metadata2.filesize()) {
    columns << Column::Filesize;
  }
  if (metadata1.filetype() != metadata2.filetype()) {
    columns << Column::Filetype;
  }
  if (metadata1.ctime() != metadata2.ctime()) {
    columns << Column::DateCreated;
  }
  if (metadata1.mtime() != metadata2.mtime()) {
    columns << Column::DateModified;
  }
  if (metadata1.playcount() != metadata2.playcount()) {
    columns << Column::PlayCount;
  }
  if (metadata1.skipcount() != metadata2.skipcount()) {
    columns << Column::SkipCount;
  }
  if (metadata1.lastplayed() != metadata2.lastplayed()) {
    columns << Column::LastPlayed;
  }
  if (metadata1.comment() != metadata2.comment()) {
    columns << Column::Comment;
  }
  if (metadata1.grouping() != metadata2.grouping()) {
    columns << Column::Grouping;
  }
  if (metadata1.source() != metadata2.source()) {
    columns << Column::Source;
  }
  if (metadata1.rating() != metadata2.rating()) {
    columns << Column::Rating;
  }
  if (metadata1.has_cue() != metadata2.has_cue()) {
    columns << Column::HasCUE;
  }
  if (metadata1.ebur128_integrated_loudness_lufs() != metadata2.ebur128_integrated_loudness_lufs()) {
    columns << Column::EBUR128IntegratedLoudness;
  }
  if (metadata1.ebur128_loudness_range_lu() != metadata2.ebur128_loudness_range_lu()) {
    columns << Column::EBUR128LoudnessRange;
  }
  if (metadata1.bpm() != metadata2.bpm()) {
    columns << Column::BPM;
  }
  if (metadata1.mood() != metadata2.mood()) {
    columns << Column::Mood;
  }
  if (metadata1.initial_key() != metadata2.initial_key()) {
    columns << Column::InitialKey;
  }

  return columns;

}

bool Playlist::MinorMetadataChange(const Song &old_metadata, const Song &new_metadata) {

  return new_metadata.title() == old_metadata.title() &&
         new_metadata.albumartist() == old_metadata.albumartist() &&
         new_metadata.artist() == old_metadata.artist() &&
         new_metadata.album() == old_metadata.album();

}

// Returns if two collection songs with the same ID are the same song.
// The ID of a removed song can be used again for a new song in another collection directory, while a song moved to another collection directory keeps its ID, and has the same metadata.
bool Playlist::IsSameCollectionSong(const Song &old_song, const Song &new_song) {

  if (new_song.directory_id() == old_song.directory_id()) return true;

  return new_song.title() == old_song.title() &&
         new_song.artist() == old_song.artist() &&
         new_song.album() == old_song.album() &&
         new_song.beginning_nanosec() == old_song.beginning_nanosec() &&
         new_song.length_nanosec() == old_song.length_nanosec();

}

bool Playlist::UpdateItemMetadata(PlaylistItemPtr item, const Song &new_metadata, const bool stream_metadata_update) {

  // The rows are looked up in item_rows_, this is called for every changed collection song, and scanning the whole playlist for each would be slow for large playlists.
  bool any_changed = false;
  const QList<int> rows = ItemRows(item.get());
  for (const int row : rows) {
    // Make sure the row still contains the item, in case updating the previous row changed the playlist.
    if (row >= items_.size() || items_[row] != item) continue;
    const bool changed = UpdateItemMetadata(row, item, new_metadata, stream_metadata_update);
    if (changed) {
      any_changed = true;
    }
  }

  return any_changed;

}

// Returns the rows of the item in ascending order, using item_rows_.
QList<int> Playlist::ItemRows(const PlaylistItem *item) const {

  // The size is checked too, as a safety net in case items_ was changed without calling InvalidateItemRows().
  if (!item_rows_valid_ || item_rows_.size() != items_.size()) {
    item_rows_.clear();
    item_rows_.reserve(items_.size());
    for (int i = 0; i < items_.size(); ++i) {
      item_rows_.insert(&*items_[i], i);
    }
    item_rows_valid_ = true;
  }

  if (!item_rows_.contains(item)) return QList<int>();

  QList<int> rows = item_rows_.values(item);
  std::sort(rows.begin(), rows.end());
  return rows;

}

// Must be called whenever items_ is changed.
void Playlist::InvalidateItemRows() {

  item_rows_valid_ = false;

}

bool Playlist::UpdateItemMetadata(const int row, PlaylistItemPtr item, const Song &new_metadata, const bool stream_metadata_update) {

  if (new_metadata.IsEqual(stream_metadata_update ? item->EffectiveMetadata() : item->OriginalMetadata())) return false;

  const Song old_metadata = item->EffectiveMetadata();
  const Columns changed_columns = ChangedColumns(old_metadata, new_metadata);

  if (stream_metadata_update) {
    item->SetStreamMetadata(new_metadata);
  }
  else {
    item->SetOriginalMetadata(new_metadata);
    if (item->HasStreamMetadata()) {
      item->UpdateStreamMetadata(new_metadata);
    }
  }

  if (!changed_columns.isEmpty()) {
    RowDataChanged(row, changed_columns);
  }

  if (row == current_row()) {
    InformOfCurrentSongChange(MinorMetadataChange(old_metadata, new_metadata));
    if (new_metadata.length_nanosec() != old_metadata.length_nanosec()) {
      UpdateScrobblePoint();
    }
  }

  Q_EMIT PlaylistItemMetadataChanged(id_, item->uuid());

  return true;

}

// Updates the items which are only in the undo commands with the changed collection songs, these are not in collection_items().
void Playlist::UpdateCollectionSongsInUndoCommands(const SongList &songs) {

  if (undo_stack_->count() == 0) return;

  QHash<int, Song> songs_by_id;
  for (const Song &song : songs) {
    if (song.is_linked_collection_song() && song.id() != -1) songs_by_id.insert(song.id(), song);
  }

  const QList<QUndoCommand*> undo_commands = UndoCommands();
  for (const QUndoCommand *undo_command : undo_commands) {
    const PlaylistItemPtrList items = UndoCommandItems(undo_command);
    for (const PlaylistItemPtr &item : items) {
      // The items in the playlist are updated with UpdateItemMetadata().
      if (items_by_uuid_.value(item->uuid()) == item) continue;
      UpdateCollectionItem(item, songs_by_id);
    }
  }

}

// Keeps the changed collection songs while the playlist is restoring, the items being restored are updated with them before they are inserted.
void Playlist::UpdateCollectionSongsWhileRestoring(const SongList &songs) {

  if (!restoring_) return;

  for (const Song &song : songs) {
    if (song.is_linked_collection_song() && song.id() != -1) songs_changed_while_restoring_.insert(song.id(), song);
  }

}

// Updates an item which is not in the playlist, if its collection song is one of the songs.
void Playlist::UpdateCollectionItem(const PlaylistItemPtr &item, const QHash<int, Song> &songs_by_id) {

  if (!Song::IsLinkedCollectionSource(item->source())) return;

  const Song old_song = item->OriginalMetadata();
  const QHash<int, Song>::const_iterator it = songs_by_id.constFind(old_song.id());
  if (it == songs_by_id.constEnd() || !IsSameCollectionSong(old_song, *it)) return;

  item->SetOriginalMetadata(*it);
  if (item->HasStreamMetadata()) {
    item->UpdateStreamMetadata(*it);
  }

}

void Playlist::RowDataChanged(const int row, const Columns &columns) {

  if (columns.count() > 5) {
    const QModelIndex idx_column_first = index(row, 0);
    const QModelIndex idx_column_last = index(row, ColumnCount - 1);
    if (idx_column_first.isValid() && idx_column_last.isValid()) {
      Q_EMIT dataChanged(index(row, 0), index(row, ColumnCount - 1));
    }
  }
  else {
    for (const Column &column : columns) {
      const QModelIndex idx = index(row, static_cast<int>(column));
      if (idx.isValid()) {
        Q_EMIT dataChanged(idx, idx);
      }
    }
  }

}

void Playlist::InformOfCurrentSongChange(const bool minor) {

  const Song &metadata = current_item_metadata();
  if (!metadata.is_valid()) {
    return;
  }

  if (minor) {
    Q_EMIT CurrentSongMetadataChanged(metadata);
  }
  else {
    Q_EMIT CurrentSongChanged(metadata);
  }

}

// Grays out the songs whose file is missing, and "ungreys" and reloads the songs whose file is back.
void Playlist::InvalidateDeletedSongs() {

  CheckLocalFiles([this](const QSet<QString> &filenames, const QSet<QString> &missing_filenames) {
    QList<int> changed_rows;
    QList<int> restored_rows;
    for (int row = 0; row < items_.count(); ++row) {
      PlaylistItemPtr item = items_.value(row);
      const QUrl url = item->EffectiveMetadata().url();
      // Songs added while the files were checked are left as they are.
      if (!url.isLocalFile() || !filenames.contains(url.toLocalFile())) continue;
      const bool exists = !missing_filenames.contains(url.toLocalFile());
      if (!exists && !item->HasForegroundColor(kInvalidSongPriority)) {
        // Gray out the song if it's not there
        item->SetForegroundColor(kInvalidSongPriority, kInvalidSongColor);
        changed_rows.append(row);
      }
      else if (exists && item->HasForegroundColor(kInvalidSongPriority)) {
        item->RemoveForegroundColor(kInvalidSongPriority);
        changed_rows.append(row);
        restored_rows.append(row);
      }
    }

    // The rows were already shown when the files were checked, so they're painted again with the new color, rows next to each other together.
    qsizetype i = 0;
    while (i < changed_rows.count()) {
      const int first = changed_rows[i];
      int last = first;
      ++i;
      while (i < changed_rows.count() && changed_rows[i] == last + 1) {
        last = changed_rows[i];
        ++i;
      }
      Q_EMIT dataChanged(index(first, 0), index(last, ColumnCount - 1), QList<int>() << Qt::ForegroundRole);
    }

    // The tags of a file which is back can have changed, a missing file can't be read, so it's not reloaded.
    if (!restored_rows.isEmpty()) {
      ReloadItems(restored_rows);
    }
  });

}

// Removes from the playlist all local files that don't exist anymore.
void Playlist::RemoveDeletedSongs() {
  RemoveUnavailableSongs();
}

namespace {

struct SongSimilarHash {
  size_t operator()(const Song &song) const {
    return HashSimilar(song);
  }
};

struct SongSimilarEqual {
  size_t operator()(const Song &song1, const Song &song2) const {
    return song1.IsSimilar(song2);
  }
};

}  // namespace

void Playlist::RemoveDuplicateSongs() {

  QList<int> rows_to_remove;
  std::unordered_map<Song, int, SongSimilarHash, SongSimilarEqual> unique_songs;

  for (int row = 0; row < items_.count(); ++row) {
    const PlaylistItemPtr item = items_.value(row);
    const Song &song = item->EffectiveMetadata();

    bool found_duplicate = false;

    auto uniq_song_it = unique_songs.find(song);
    if (uniq_song_it != unique_songs.end()) {
      const Song &uniq_song = uniq_song_it->first;

      if (song.bitrate() > uniq_song.bitrate()) {
        rows_to_remove.append(unique_songs[uniq_song]);  // clazy:exclude=reserve-candidates
        unique_songs.erase(uniq_song);
        unique_songs.insert(std::make_pair(song, row));
      }
      else {
        rows_to_remove.append(row);  // clazy:exclude=reserve-candidates
      }
      found_duplicate = true;
    }

    if (!found_duplicate) {
      unique_songs.insert(std::make_pair(song, row));
    }
  }

  removeRows(rows_to_remove);

}

// Reading files on a slow or unreachable network share can take long, so the files of the playlists are checked and read in a thread pool of their own, and the threads of the global thread pool, which restores and loads playlists, are not all waiting for the files.
QThreadPool *Playlist::FileThreadPool() {

  static QPointer<QThreadPool> thread_pool;
  if (!thread_pool) {
    thread_pool = new QThreadPool(QCoreApplication::instance());
    thread_pool->setObjectName(u"PlaylistFiles"_s);
    // More than one, so the files of other playlists are read while the files of one playlist are on an unreachable share.
    thread_pool->setMaxThreadCount(kFileThreadCount);
    // The thread pool is deleted after the application instance is cleared, and running tasks, like reading CUE sheets, still need the instance to use the database, so wait for them before that.
    qAddPostRoutine([]() {
      if (thread_pool) thread_pool->waitForDone();
    });
  }

  return thread_pool;

}

// Checks in another thread which local files of the songs are missing, and calls the function with the checked and the missing file names in the GUI thread.
QFuture<QSet<QString>> Playlist::CheckLocalFiles(const std::function<void(const QSet<QString> &filenames, const QSet<QString> &missing_filenames)> &finished) {

  // Only local files are checked, each file once, since the tracks of a CUE sheet have the same file.
  QSet<QString> filenames;
  for (const PlaylistItemPtr &item : std::as_const(items_)) {
    const QUrl url = item->EffectiveMetadata().url();
    if (url.isLocalFile()) filenames << url.toLocalFile();
  }
  if (filenames.isEmpty() || file_tasks_cancelled_) return QFuture<QSet<QString>>();

  // Checking files on a slow or unreachable network share can take long, so it's not done in the GUI thread.
  QFuture<QSet<QString>> future = QtConcurrent::run(FileThreadPool(), [filenames](QPromise<QSet<QString>> &promise) {
    QSet<QString> missing_filenames;
    for (const QString &filename : filenames) {
      if (promise.isCanceled()) return;
      if (!QFile::exists(filename)) missing_filenames << filename;
    }
    promise.addResult(missing_filenames);
  });

  // The playlist can have changed while the files were checked, so the rows are found again by the function.
  QFutureWatcher<QSet<QString>> *watcher = new QFutureWatcher<QSet<QString>>(this);
  QObject::connect(watcher, &QFutureWatcher<QSet<QString>>::finished, this, [watcher, filenames, finished]() {
    watcher->deleteLater();
    if (watcher->future().resultCount() == 0) return;
    finished(filenames, watcher->result());
  });
  watcher->setFuture(future);
  // The file threads are shared by the playlists, the check of a deleted playlist is skipped, or stopped at the next file, so the checks of the other playlists and exiting don't wait for it.
  QObject::connect(watcher, &QObject::destroyed, watcher, [future]() mutable { future.cancel(); });
  QObject::connect(this, &Playlist::FileTasksCancelled, watcher, [future]() mutable { future.cancel(); });

  return future;

}

// Stops reading files when exiting, also the CUE sheets of a playlist being restored, unless it has unsaved changes, which are saved with the restored items.
void Playlist::CancelFileTasks() {

  file_tasks_cancelled_ = true;
  Q_EMIT FileTasksCancelled();

  if (restoring_ && !has_unsaved_changes()) {
    restore_cue_future_.cancel();
  }

}

void Playlist::RemoveUnavailableSongs() {

  CheckLocalFiles([this](const QSet<QString> &filenames, const QSet<QString> &missing_filenames) {
    Q_UNUSED(filenames)
    if (missing_filenames.isEmpty()) return;
    QList<int> rows_to_remove;
    for (int row = 0; row < items_.count(); ++row) {
      const QUrl url = items_.value(row)->EffectiveMetadata().url();
      if (url.isLocalFile() && missing_filenames.contains(url.toLocalFile())) {
        rows_to_remove.append(row);
      }
    }
    removeRows(rows_to_remove);
  });

}

// If this playlist contains the current item, this method will apply the "valid" flag on it.
// If the "valid" flag is false, the song will be greyed out. Otherwise, the grey color will be undone.
// If the song is a local file, and it's valid but non-existent or invalid but exists, the
// song will be reloaded to even out the situation because obviously something has changed.
// This returns true if this playlist had current item when the method was invoked.
bool Playlist::ApplyValidityOnCurrentSong(const QUrl &url, const bool valid) {

  const PlaylistItemPtr current = current_item();

  if (current) {
    const Song current_song = current->EffectiveMetadata();

    // If validity has changed, reload the item
    if (current_song.source() == Song::Source::LocalFile || current_song.source() == Song::Source::Collection) {
      if (current_song.url() == url && current_song.url().isLocalFile() && current_song.is_valid() != QFile::exists(current_song.url().toLocalFile())) {
        ReloadItems(QList<int>() << current_row());
      }
    }

    // Gray out the song if it's now broken; otherwise undo the gray color
    if (valid) {
      current->RemoveForegroundColor(kInvalidSongPriority);
    }
    else {
      current->SetForegroundColor(kInvalidSongPriority, kInvalidSongColor);
    }
  }

  return static_cast<bool>(current);

}

void Playlist::SetColumnAlignment(const ColumnAlignmentMap &alignment) {
  column_alignments_ = alignment;
}

void Playlist::SkipTracks(const QModelIndexList &source_indexes) {

  for (const QModelIndex &source_index : source_indexes) {
    PlaylistItemPtr track_to_skip = item_at(source_index.row());
    track_to_skip->SetShouldSkip(!(track_to_skip->GetShouldSkip()));
    Q_EMIT dataChanged(index(source_index.row(), 0), index(source_index.row(), ColumnCount - 1));
  }

  Q_EMIT PlayableItemsChanged();

}

void Playlist::UpdateScrobblePoint(const qint64 seek_point_nanosec) {
  UpdateScrobblePoint(seek_point_nanosec, current_item_metadata().length_nanosec());
}

void Playlist::UpdateScrobblePoint(const qint64 seek_point_nanosec, const qint64 length_nanosec) {

  if (seek_point_nanosec <= 0) {
    if (length_nanosec == 0) {
      scrobble_point_ = kMaxScrobblePointNsecs;
    }
    else {
      scrobble_point_ = std::clamp(length_nanosec / 2, kMinScrobblePointNsecs, kMaxScrobblePointNsecs);
    }
  }
  else {
    if (length_nanosec <= 0) {
      scrobble_point_ = seek_point_nanosec + kMaxScrobblePointNsecs;
    }
    else {
      scrobble_point_ = std::clamp(seek_point_nanosec + (length_nanosec / 2), seek_point_nanosec + kMinScrobblePointNsecs, seek_point_nanosec + kMaxScrobblePointNsecs);
    }
  }

  scrobbled_ = false;

}

void Playlist::SetScrobbleState(const bool scrobbled, const qint64 scrobble_point_nanosec) {

  scrobbled_ = scrobbled;
  scrobble_point_ = scrobble_point_nanosec;

}

// Saves the cover of songs which are not in the collection in the playlist, since it's not saved anywhere else.
// The song has the manual cover which was loaded, the result only has the image.
void Playlist::AlbumCoverLoaded(const Song &song, const AlbumCoverLoaderResult &result) {

  if (song.source() != Song::Source::LocalFile && song.source() != Song::Source::CDDA && song.source() != Song::Source::Device) return;

  const bool art_manual_loaded = result.type == AlbumCoverLoaderResult::Type::Manual && song.art_manual().isLocalFile();
  if (!art_manual_loaded && result.type != AlbumCoverLoaderResult::Type::Unset) return;

  const PlaylistItemPtr item = current_item();
  if (!item) return;

  const Song item_song = item->EffectiveMetadata();
  if (item_song != song) return;

  const QUrl art_manual = art_manual_loaded ? song.art_manual() : QUrl();
  if (item_song.art_manual() == art_manual) return;

  qLog(Debug) << "Updating art manual for local song" << song.title() << song.album() << "to" << art_manual << "in playlist.";
  item->SetArtManual(art_manual);
  ScheduleSaveItem(item);

}

int Playlist::dynamic_history_length() const {
  return dynamic_playlist_ && last_played_item_index_.isValid() ? last_played_item_index_.row() + 1 : 0;
}

// The number of items in a dynamic playlist which are left to play.
int Playlist::dynamic_future_length() const {
  return dynamic_playlist_ ? static_cast<int>(items_.count()) - dynamic_history_length() : 0;
}

void Playlist::TurnOffDynamicPlaylist() {

  dynamic_playlist_.reset();
  ResetDynamicItemsPending();

  if (playlist_sequence_) {
    ShuffleModeChanged(ShuffleMode());
  }

  Q_EMIT DynamicModeChanged(false);

  ScheduleSave();

}

// Changes rating of a song to the given value asynchronously
void Playlist::RateSong(const QModelIndex &idx, const float rating) {

  if (has_item_at(idx.row())) {
    const PlaylistItemPtr item = item_at(idx.row());
    if (item && item->IsLocalCollectionItem() && item->EffectiveMetadata().id() != -1) {
      collection_backend_->UpdateSongRatingAsync(item->EffectiveMetadata().id(), rating);
    }
  }

}

void Playlist::RateSongs(const QModelIndexList &index_list, const float rating) {

  QList<int> id_list;
  for (const QModelIndex &idx : index_list) {
    const int row = idx.row();
    if (has_item_at(row)) {
      const PlaylistItemPtr item = item_at(row);
      if (item && item->IsLocalCollectionItem() && item->EffectiveMetadata().id() != -1) {
        id_list << item->EffectiveMetadata().id();  // clazy:exclude=reserve-candidates
      }
    }
  }
  collection_backend_->UpdateSongsRatingAsync(id_list, rating);

}
