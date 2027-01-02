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

#include <algorithm>
#include <utility>
#include <memory>

#include <QObject>
#include <QThread>
#include <QFuture>
#include <QPromise>
#include <QMutex>
#include <QIODevice>
#include <QDir>
#include <QFile>
#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QUuid>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlRecord>

#include "includes/shared_ptr.h"
#include "core/database.h"
#include "core/logging.h"
#include "core/scopedsqltransaction.h"
#include "core/song.h"
#include "core/sqlquery.h"
#include "collection/collectionbackend.h"
#include "tagger/taggerclient.h"
#include "playlistitem.h"
#include "playlistitemsavedata.h"
#include "playlistbackend.h"
#include "playlistparsers/cueparser.h"
#include "smartplaylists/playlistgenerator.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

namespace {
constexpr int kSongTableJoins = 2;
}

PlaylistBackend::PlaylistBackend(const SharedPtr<Database> database,
                                 const SharedPtr<TaggerClient> tagger_client,
                                 const SharedPtr<CollectionBackend> collection_backend,
                                 QObject *parent)
    : QObject(parent),
      database_(database),
      tagger_client_(tagger_client),
      collection_backend_(collection_backend),
      original_thread_(nullptr) {

  setObjectName(QLatin1String(QObject::metaObject()->className()));

  original_thread_ = thread();

}

void PlaylistBackend::Close() {

  if (database_) {
    QMutexLocker l(database_->Mutex());
    database_->Close();
  }

}

void PlaylistBackend::ExitAsync() {
  QMetaObject::invokeMethod(this, &PlaylistBackend::Exit, Qt::QueuedConnection);
}

void PlaylistBackend::Exit() {

  Q_ASSERT(QThread::currentThread() == thread());

  moveToThread(original_thread_);
  Q_EMIT ExitFinished();

}

PlaylistBackend::PlaylistList PlaylistBackend::GetAllPlaylists() {
  return GetPlaylists(GetPlaylistsFlags::GetPlaylists_All);
}

PlaylistBackend::PlaylistList PlaylistBackend::GetAllOpenPlaylists() {
  return GetPlaylists(GetPlaylistsFlags::GetPlaylists_OpenInUi);
}

PlaylistBackend::PlaylistList PlaylistBackend::GetAllFavoritePlaylists() {
  return GetPlaylists(GetPlaylistsFlags::GetPlaylists_Favorite);
}

PlaylistBackend::PlaylistList PlaylistBackend::GetPlaylists(const GetPlaylistsFlags flags) {

  QMutexLocker l(database_->Mutex());
  QSqlDatabase db(database_->Connect());

  PlaylistList ret;

  QStringList condition_list;
  if (flags & GetPlaylistsFlags::GetPlaylists_OpenInUi) {
    condition_list << u"ui_order != -1"_s;
  }
  if (flags & GetPlaylistsFlags::GetPlaylists_Favorite) {
    condition_list << u"is_favorite != 0"_s;
  }
  QString condition;
  if (!condition_list.isEmpty()) {
    condition = " WHERE "_L1 + condition_list.join(" OR "_L1);
  }

  SqlQuery q(db);
  q.prepare(u"SELECT ROWID, name, last_played, special_type, ui_path, is_favorite, dynamic_playlist_type, dynamic_playlist_data, dynamic_playlist_backend, sort_column, sort_order FROM playlists "_s + condition + u" ORDER BY ui_order"_s);
  if (!q.Exec()) {
    database_->ReportErrors(q);
    return ret;
  }

  while (q.next()) {
    Playlist p;
    p.id = q.value(0).toInt();
    p.name = q.value(1).toString();
    p.last_played = q.value(2).toInt();
    p.special_type = q.value(3).toString();
    p.ui_path = q.value(4).toString();
    p.favorite = q.value(5).toBool();
    p.dynamic_type = static_cast<PlaylistGenerator::Type>(q.value(6).toInt());
    p.dynamic_data = q.value(7).toByteArray();
    p.dynamic_backend = q.value(8).toString();
    p.sort_column = q.value(9).toInt();
    p.sort_order = q.value(10).toInt() == static_cast<int>(Qt::DescendingOrder) ? Qt::DescendingOrder : Qt::AscendingOrder;
    ret << p;
  }

  if (q.lastError().isValid()) {
    database_->ReportErrors(q);
  }

  return ret;

}

// An error reading the playlist can't be told from a playlist without items, or one which doesn't exist, by the result, so success is set to false on errors.
PlaylistBackend::Playlist PlaylistBackend::GetPlaylist(const int id, bool *success) {

  if (success) *success = false;

  QMutexLocker l(database_->Mutex());
  QSqlDatabase db(database_->Connect());

  SqlQuery q(db);
  q.prepare(u"SELECT ROWID, name, last_played, special_type, ui_path, is_favorite, dynamic_playlist_type, dynamic_playlist_data, dynamic_playlist_backend, sort_column, sort_order FROM playlists WHERE ROWID=:id"_s);

  q.BindValue(u":id"_s, id);
  if (!q.Exec()) {
    database_->ReportErrors(q);
    return Playlist();
  }

  const bool found = q.next();
  if (q.lastError().isValid()) {
    database_->ReportErrors(q);
    return Playlist();
  }

  if (success) *success = true;

  if (!found) return Playlist();

  Playlist p;
  p.id = q.value(0).toInt();
  p.name = q.value(1).toString();
  p.last_played = q.value(2).toInt();
  p.special_type = q.value(3).toString();
  p.ui_path = q.value(4).toString();
  p.favorite = q.value(5).toBool();
  p.dynamic_type = static_cast<PlaylistGenerator::Type>(q.value(6).toInt());
  p.dynamic_data = q.value(7).toByteArray();
  p.dynamic_backend = q.value(8).toString();
  p.sort_column = q.value(9).toInt();
  p.sort_order = q.value(10).toInt() == static_cast<int>(Qt::DescendingOrder) ? Qt::DescendingOrder : Qt::AscendingOrder;

  return p;

}

QString PlaylistBackend::PlaylistItemsQuery() {

  // The row order of a playlist is its ROWID order, without ORDER BY the items would be returned in the order of the index on the playlist and the UUID.
  return QStringLiteral("SELECT %1, %2, p.type, p.uuid FROM playlist_items AS p "
                        "LEFT JOIN songs ON p.type = songs.source AND p.collection_id = songs.ROWID "
                        "WHERE p.playlist = :playlist "
                        "ORDER BY p.ROWID"
                        ).arg(Song::JoinSpec(u"songs"_s),
                              Song::JoinSpec(u"p"_s));

}

// Reads the items, and the CUE sheets of the CUE tracks, see ReadPlaylistItems() and RestoreCueData().
PlaylistItemPtrList PlaylistBackend::GetPlaylistItems(const int playlist_id, bool *success) {

  PlaylistItemPtrList playlist_items = ReadPlaylistItems(playlist_id, success);
  RestoreCueData(playlist_items);

  return playlist_items;

}

// Reads the items from the database only, without reading the CUE sheets, which can be on a slow or unreachable network share.
PlaylistItemPtrList PlaylistBackend::ReadPlaylistItems(const int playlist_id, bool *success) {

  PlaylistItemPtrList playlist_items;

  {

    QMutexLocker l(database_->Mutex());
    QSqlDatabase db(database_->Connect());
    SqlQuery q(db);
    // Forward iterations only may be faster
    q.setForwardOnly(true);
    q.prepare(PlaylistItemsQuery());
    q.BindValue(u":playlist"_s, playlist_id);
    // Don't return early on errors, the connection must be closed below.
    if (q.Exec()) {
      while (q.next()) {
        playlist_items << NewPlaylistItemFromQuery(q.record());
      }
    }
    // Reading the rows can also fail, then next() returns false like after the last row.
    const bool failed = q.lastError().isValid();
    if (failed) {
      database_->ReportErrors(q);
      playlist_items.clear();
    }
    if (success) *success = !failed;

  }

  CloseInConcurrentThread();

  return playlist_items;

}

// Closes the database connection of the current thread when it's a concurrent thread, since the connection is unique to the thread.
void PlaylistBackend::CloseInConcurrentThread() {

  // The original thread is the main thread, the application instance can't be used here, since it can be destroyed while a thread is still running.
  if (QThread::currentThread() != thread() && QThread::currentThread() != original_thread_) {
    Close();
  }

}

// Reads the items like ReadPlaylistItems(), after the saves which are queued before it, and before a removal which is queued after it.
// The future has no result if the items could not be read, or if the backend exits before they are read.
QFuture<PlaylistItemPtrList> PlaylistBackend::ReadPlaylistItemsAsync(const int playlist_id) {

  SharedPtr<QPromise<PlaylistItemPtrList>> promise = make_shared<QPromise<PlaylistItemPtrList>>();
  promise->start();
  const QFuture<PlaylistItemPtrList> future = promise->future();
  QMetaObject::invokeMethod(this, [this, promise, playlist_id]() {
    bool success = false;
    const PlaylistItemPtrList playlist_items = ReadPlaylistItems(playlist_id, &success);
    if (success) promise->addResult(playlist_items);
    promise->finish();
  }, Qt::QueuedConnection);

  return future;

}

SongList PlaylistBackend::GetPlaylistSongs(const int playlist_id, bool *success) {

  return SongsFromItems(GetPlaylistItems(playlist_id, success));

}

// The songs of the items, without the collection songs which were deleted from the collection.
SongList PlaylistBackend::SongsFromItems(const PlaylistItemPtrList &playlist_items) {

  SongList songs;
  songs.reserve(playlist_items.count());
  for (const PlaylistItemPtr &item : playlist_items) {
    const Song song = item->EffectiveMetadata();
    if (item->source() == Song::Source::Collection && song.url().isEmpty()) continue;
    songs << song;
  }

  return songs;

}

PlaylistItemPtr PlaylistBackend::NewPlaylistItemFromQuery(const QSqlRecord &record) {

  // The song tables get joined first
  const int playlist_row = static_cast<int>(Song::kRowIdColumns.count()) * kSongTableJoins;
  const Song::Source source = static_cast<Song::Source>(record.value(playlist_row).toInt());
  const QUuid uuid = QUuid::fromString(record.value(playlist_row + 1).toString());
  PlaylistItemPtr item = PlaylistItem::NewFromSource(source, uuid);
  item->InitFromQuery(record);

  return item;

}

bool PlaylistBackend::HasCueData(const PlaylistItemPtrList &playlist_items) {

  return std::any_of(playlist_items.cbegin(), playlist_items.cend(), [](const PlaylistItemPtr &item) { return item->source() == Song::Source::LocalFile && item->EffectiveMetadata().has_cue(); });

}

// Applies the metadata of the CUE sheets to the CUE tracks.
// When is_canceled returns true, it stops before the next item, then the items after it are not restored.
void PlaylistBackend::RestoreCueData(PlaylistItemPtrList &playlist_items, const std::function<bool()> &is_canceled) {

  if (!HasCueData(playlist_items)) return;

  // The CUE sheets and tags are read after the database mutex is released, since reading them can take a while, and other threads, also the GUI thread, wait for the mutex.
  // It's probable that we'll have a few songs associated with the same CUE, so we're caching results of parsing CUEs
  SharedPtr<NewSongFromQueryState> state = make_shared<NewSongFromQueryState>();
  for (PlaylistItemPtr &item : playlist_items) {
    if (is_canceled && is_canceled()) break;
    item = RestoreCueData(item, state);
  }

}

// If song had a CUE and the CUE still exists, the metadata from it will be applied here.
// Otherwise the saved metadata is kept, the tags and the length of the audio file are for the whole file, not for the track.

PlaylistItemPtr PlaylistBackend::RestoreCueData(PlaylistItemPtr item, SharedPtr<NewSongFromQueryState> state) {

  // This method applies only to file-type PlaylistItems
  if (item->source() != Song::Source::LocalFile) return item;

  CueParser cue_parser(tagger_client_, collection_backend_);

  const Song song = item->EffectiveMetadata();
  // We're only interested in .cue songs here
  if (!song.has_cue()) return item;

  const QString cue_path = song.cue_path();

  SongList songs;
  {
    QMutexLocker locker(&state->mutex_);

    if (!state->cached_cues_.contains(cue_path)) {
      // A CUE sheet which can't be read is remembered too, so it's only tried once for all its tracks, that can take long on an unreachable network share.
      QFile cue_file(cue_path);
      if (cue_file.exists() && cue_file.open(QIODevice::ReadOnly)) {
        // The tracks are not looked up in the collection, the item is still a file when its folder was added to the collection, and a file item with a collection song can't be rated, and its plays are not counted.
        songs = cue_parser.Load(&cue_file, cue_path, QDir(cue_path.section(u'/', 0, -2)), false).songs;
        cue_file.close();
      }
      state->cached_cues_[cue_path] = songs;
    }
    else {
      songs = state->cached_cues_[cue_path];
    }
  }

  for (const Song &from_list : std::as_const(songs)) {
    if (from_list.url().toEncoded() == song.url().toEncoded() && from_list.beginning_nanosec() == song.beginning_nanosec()) {
      // We found a matching section, use the CUE metadata for the item.
      // The item is kept, a new item would get a new ID, so the whole playlist would be saved again every time it's loaded.
      // The play statistics, the rating and the cover set by the user are saved with the item, and not in the CUE sheet, so they are kept.
      // The play count and the rating of the song from the CUE sheet are read from the audio file, which all the tracks share, so the saved ones are kept also when they are 0 or not set.
      const Song saved_song = item->OriginalMetadata();
      Song cue_song = from_list;
      cue_song.MergeUserSetData(saved_song, false, false);
      cue_song.set_playcount(saved_song.playcount());
      cue_song.set_rating(saved_song.rating());
      item->SetOriginalMetadata(cue_song);
      return item;
    }
  }

  // There's no such section in the related .cue
  return item;

}

bool PlaylistBackend::CheckTransactionStarted(const ScopedSqlTransaction &transaction) {

  if (transaction.started()) return true;

  database_->ReportError(tr("Could not save the playlist changes to the database, the transaction could not be started: %1").arg(transaction.error()));

  return false;

}

void PlaylistBackend::CommitTransaction(ScopedSqlTransaction &transaction) {

  // The changes are rolled back when the commit fails, like when the disk is full.
  if (!transaction.Commit()) {
    database_->ReportError(tr("Could not save the playlist changes to the database: %1").arg(transaction.error()));
  }

}

void PlaylistBackend::SavePlaylistAsync(const int playlist_id, const PlaylistItemSaveDataList &items, const int last_played, PlaylistGeneratorPtr dynamic) {

  QMetaObject::invokeMethod(this, "SavePlaylist", Qt::QueuedConnection, Q_ARG(int, playlist_id), Q_ARG(PlaylistItemSaveDataList, items), Q_ARG(int, last_played), Q_ARG(PlaylistGeneratorPtr, dynamic));

}

void PlaylistBackend::SavePlaylist(const int playlist_id, const PlaylistItemSaveDataList &items, const int last_played, PlaylistGeneratorPtr dynamic) {

  QMutexLocker l(database_->Mutex());
  QSqlDatabase db(database_->Connect());

  qLog(Debug) << "Saving playlist" << playlist_id;

  ScopedSqlTransaction transaction(&db);
  if (!CheckTransactionStarted(transaction)) return;

  // The save is queued, the items of a playlist which was removed before it runs are not saved again.
  {
    SqlQuery q(db);
    q.prepare(u"SELECT ROWID FROM playlists WHERE ROWID = :playlist"_s);
    q.BindValue(u":playlist"_s, playlist_id);
    if (!q.Exec()) {
      database_->ReportErrors(q);
      return;
    }
    if (!q.next()) {
      qLog(Debug) << "Not saving removed playlist" << playlist_id;
      return;
    }
  }

  // Clear the existing items in the playlist
  {
    SqlQuery q(db);
    q.prepare(u"DELETE FROM playlist_items WHERE playlist = :playlist"_s);
    q.BindValue(u":playlist"_s, playlist_id);
    if (!q.Exec()) {
      database_->ReportErrors(q);
      return;
    }
  }

  // Save the new ones, the query is prepared once for all items.
  SqlQuery insert_query(db);
  insert_query.prepare(u"INSERT INTO playlist_items (playlist, type, uuid, collection_id, "_s + Song::kColumnSpec + u") VALUES (:playlist, :type, :uuid, :collection_id, "_s + Song::kBindSpec + u")"_s);
  for (const PlaylistItemSaveData &item : items) {
    insert_query.BindValue(u":playlist"_s, playlist_id);
    insert_query.BindValue(u":type"_s, static_cast<int>(item.source));
    insert_query.BindValue(u":uuid"_s, item.uuid.toString(QUuid::WithoutBraces));
    insert_query.BindValue(u":collection_id"_s, item.collection_id);
    item.song.BindToQuery(&insert_query);
    if (!insert_query.Exec()) {
      database_->ReportErrors(insert_query);
      return;
    }
  }

  // Update the last played track number
  {
    SqlQuery q(db);
    q.prepare(u"UPDATE playlists SET last_played=:last_played, dynamic_playlist_type=:dynamic_type, dynamic_playlist_data=:dynamic_data, dynamic_playlist_backend=:dynamic_backend WHERE ROWID=:playlist"_s);
    q.BindValue(u":last_played"_s, last_played);
    if (dynamic) {
      q.BindValue(u":dynamic_type"_s, static_cast<int>(dynamic->type()));
      q.BindValue(u":dynamic_data"_s, dynamic->Save());
      q.BindValue(u":dynamic_backend"_s, dynamic->collection()->songs_table());
    }
    else {
      q.BindValue(u":dynamic_type"_s, 0);
      q.BindValue(u":dynamic_data"_s, QByteArray());
      q.BindValue(u":dynamic_backend"_s, QString());
    }
    q.BindValue(u":playlist"_s, playlist_id);
    if (!q.Exec()) {
      database_->ReportErrors(q);
      return;
    }
  }

  CommitTransaction(transaction);

}

void PlaylistBackend::SavePlaylistItemsAsync(const int playlist_id, const PlaylistItemSaveDataList &items) {

  QMetaObject::invokeMethod(this, "SavePlaylistItems", Qt::QueuedConnection, Q_ARG(int, playlist_id), Q_ARG(PlaylistItemSaveDataList, items));

}

void PlaylistBackend::SavePlaylistItems(const int playlist_id, const PlaylistItemSaveDataList &items) {

  QMutexLocker l(database_->Mutex());
  QSqlDatabase db(database_->Connect());

  qLog(Debug) << "Saving" << items.count() << "items in playlist" << playlist_id;

  ScopedSqlTransaction transaction(&db);
  if (!CheckTransactionStarted(transaction)) return;

  // The row order of a playlist is its ROWID order, which an update leaves alone, unlike the delete and re-insert SavePlaylist() does.
  // The query is prepared once for all items.
  SqlQuery update_query(db);
  update_query.prepare(u"UPDATE playlist_items SET type=:type, collection_id=:collection_id, "_s + Song::kUpdateSpec + u" WHERE playlist=:playlist AND uuid=:uuid"_s);
  for (const PlaylistItemSaveData &item : items) {
    update_query.BindValue(u":playlist"_s, playlist_id);
    update_query.BindValue(u":type"_s, static_cast<int>(item.source));
    update_query.BindValue(u":uuid"_s, item.uuid.toString(QUuid::WithoutBraces));
    update_query.BindValue(u":collection_id"_s, item.collection_id);
    item.song.BindToQuery(&update_query);
    if (!update_query.Exec()) {
      database_->ReportErrors(update_query);
      return;
    }
  }

  CommitTransaction(transaction);

}

void PlaylistBackend::SavePlaylistLastPlayedAsync(const int playlist_id, const int last_played) {

  QMetaObject::invokeMethod(this, "SavePlaylistLastPlayed", Qt::QueuedConnection, Q_ARG(int, playlist_id), Q_ARG(int, last_played));

}

void PlaylistBackend::SavePlaylistLastPlayed(const int playlist_id, const int last_played) {

  QMutexLocker l(database_->Mutex());
  QSqlDatabase db(database_->Connect());

  qLog(Debug) << "Saving last played" << last_played << "in playlist" << playlist_id;

  SqlQuery q(db);
  q.prepare(u"UPDATE playlists SET last_played=:last_played WHERE ROWID=:playlist"_s);
  q.BindValue(u":last_played"_s, last_played);
  q.BindValue(u":playlist"_s, playlist_id);

  if (!q.Exec()) {
    database_->ReportErrors(q);
  }

}

void PlaylistBackend::SavePlaylistSortAsync(const int playlist_id, const int sort_column, const Qt::SortOrder sort_order) {

  QMetaObject::invokeMethod(this, [this, playlist_id, sort_column, sort_order]() { SavePlaylistSort(playlist_id, sort_column, sort_order); }, Qt::QueuedConnection);

}

void PlaylistBackend::SavePlaylistSort(const int playlist_id, const int sort_column, const Qt::SortOrder sort_order) {

  QMutexLocker l(database_->Mutex());
  QSqlDatabase db(database_->Connect());

  SqlQuery q(db);
  q.prepare(u"UPDATE playlists SET sort_column=:sort_column, sort_order=:sort_order WHERE ROWID=:playlist"_s);
  q.BindValue(u":sort_column"_s, sort_column);
  q.BindValue(u":sort_order"_s, static_cast<int>(sort_order));
  q.BindValue(u":playlist"_s, playlist_id);

  if (!q.Exec()) {
    database_->ReportErrors(q);
  }

}

int PlaylistBackend::CreatePlaylist(const QString &name, const QString &special_type) {

  QMutexLocker l(database_->Mutex());
  QSqlDatabase db(database_->Connect());

  SqlQuery q(db);
  q.prepare(u"INSERT INTO playlists (name, special_type) VALUES (:name, :special_type)"_s);
  q.BindValue(u":name"_s, name);
  q.BindValue(u":special_type"_s, special_type);
  if (!q.Exec()) {
    database_->ReportErrors(q);
    return -1;
  }

  return q.lastInsertId().toInt();

}

// Removes the playlist after the saves which are queued before it, so a queued save of the playlist doesn't run after it's removed.
void PlaylistBackend::RemovePlaylistAsync(const int id) {

  QMetaObject::invokeMethod(this, [this, id]() { RemovePlaylist(id); }, Qt::QueuedConnection);

}

// Emits PlaylistSaved() after the saves which are queued before it are done.
void PlaylistBackend::NotifyPlaylistSavedAsync(const int id, const quint64 sequence) {

  QMetaObject::invokeMethod(this, [this, id, sequence]() { Q_EMIT PlaylistSaved(id, sequence); }, Qt::QueuedConnection);

}

void PlaylistBackend::RemovePlaylist(int id) {

  QMutexLocker l(database_->Mutex());
  QSqlDatabase db(database_->Connect());

  ScopedSqlTransaction transaction(&db);
  if (!CheckTransactionStarted(transaction)) return;

  {
    SqlQuery q(db);
    q.prepare(u"DELETE FROM playlists WHERE ROWID=:id"_s);
    q.BindValue(u":id"_s, id);
    if (!q.Exec()) {
      database_->ReportErrors(q);
      return;
    }
  }

  {
    SqlQuery q(db);
    q.prepare(u"DELETE FROM playlist_items WHERE playlist=:id"_s);
    q.BindValue(u":id"_s, id);
    if (!q.Exec()) {
      database_->ReportErrors(q);
      return;
    }
  }

  CommitTransaction(transaction);

}

void PlaylistBackend::RenamePlaylist(const int id, const QString &new_name) {

  QMutexLocker l(database_->Mutex());
  QSqlDatabase db(database_->Connect());
  SqlQuery q(db);
  q.prepare(u"UPDATE playlists SET name=:name WHERE ROWID=:id"_s);
  q.BindValue(u":name"_s, new_name);
  q.BindValue(u":id"_s, id);

  if (!q.Exec()) {
    database_->ReportErrors(q);
  }

}

void PlaylistBackend::FavoritePlaylist(const int id, const bool is_favorite) {

  QMutexLocker l(database_->Mutex());
  QSqlDatabase db(database_->Connect());
  SqlQuery q(db);
  q.prepare(u"UPDATE playlists SET is_favorite=:is_favorite WHERE ROWID=:id"_s);
  q.BindValue(u":is_favorite"_s, is_favorite ? 1 : 0);
  q.BindValue(u":id"_s, id);

  if (!q.Exec()) {
    database_->ReportErrors(q);
  }

}

// Saves the order of the open playlists, and marks the closed playlists as closed, other playlists are not changed.
void PlaylistBackend::SetPlaylistOrder(const QList<int> &ids, const QList<int> &closed_ids) {

  QMutexLocker l(database_->Mutex());
  QSqlDatabase db(database_->Connect());
  ScopedSqlTransaction transaction(&db);
  if (!CheckTransactionStarted(transaction)) return;

  SqlQuery q(db);
  q.prepare(u"UPDATE playlists SET ui_order=-1 WHERE ROWID=:id"_s);
  for (const int id : closed_ids) {
    q.BindValue(u":id"_s, id);
    if (!q.Exec()) {
      database_->ReportErrors(q);
      return;
    }
  }

  q.prepare(u"UPDATE playlists SET ui_order=:index WHERE ROWID=:id"_s);
  for (int i = 0; i < ids.count(); ++i) {
    q.BindValue(u":index"_s, i);
    q.BindValue(u":id"_s, ids[i]);
    if (!q.Exec()) {
      database_->ReportErrors(q);
      return;
    }
  }

  CommitTransaction(transaction);

}

void PlaylistBackend::SetPlaylistUiPath(const int id, const QString &path) {

  QMutexLocker l(database_->Mutex());
  QSqlDatabase db(database_->Connect());
  SqlQuery q(db);
  q.prepare(u"UPDATE playlists SET ui_path=:path WHERE ROWID=:id"_s);

  ScopedSqlTransaction transaction(&db);
  if (!CheckTransactionStarted(transaction)) return;

  q.BindValue(u":path"_s, path);
  q.BindValue(u":id"_s, id);
  if (!q.Exec()) {
    database_->ReportErrors(q);
    return;
  }

  CommitTransaction(transaction);

}
