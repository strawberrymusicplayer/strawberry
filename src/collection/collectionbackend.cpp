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
#include <optional>
#include <utility>

#include <QtGlobal>
#include <QObject>
#include <QApplication>
#include <QThread>
#include <QMutex>
#include <QSet>
#include <QHash>
#include <QMap>
#include <QList>
#include <QVariant>
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QDir>
#include <QFileInfo>
#include <QDateTime>
#include <QRegularExpression>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSqlError>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/database.h"
#include "core/scopedsqltransaction.h"
#include "core/song.h"
#include "utilities/fileutils.h"

#include "collectiondirectory.h"
#include "collectionsubdirectory.h"
#include "collectionbackend.h"
#include "collectionquery.h"
#include "collectiontask.h"

using namespace Qt::Literals::StringLiterals;

CollectionBackend::CollectionBackend(QObject *parent)
    : CollectionBackendInterface(parent),
      db_(nullptr),
      task_manager_(nullptr),
      source_(Song::Source::Unknown),
      original_thread_(nullptr) {

  original_thread_ = thread();

}

CollectionBackend::~CollectionBackend() {

  qLog(Debug) << "Collection backend" << this << "deleted";

}

void CollectionBackend::Init(SharedPtr<Database> db, SharedPtr<TaskManager> task_manager, const Song::Source source, const QString &songs_table, const QString &dirs_table, const QString &subdirs_table) {

  setObjectName(source == Song::Source::Collection ? QLatin1String(QObject::metaObject()->className()) : QStringLiteral("%1%2").arg(Song::DescriptionForSource(source), QLatin1String(QObject::metaObject()->className())));

  db_ = db;
  task_manager_ = task_manager;
  source_ = source;
  songs_table_ = songs_table;
  dirs_table_ = dirs_table;
  subdirs_table_ = subdirs_table;

}

void CollectionBackend::Close() {

  if (db_) {
    QMutexLocker l(db_->Mutex());
    db_->Close();
  }

}

void CollectionBackend::ExitAsync() {
  QMetaObject::invokeMethod(this, &CollectionBackend::Exit, Qt::QueuedConnection);
}

void CollectionBackend::Exit() {

  Q_ASSERT(QThread::currentThread() == thread());

  moveToThread(original_thread_);
  Q_EMIT ExitFinished();

}

void CollectionBackend::ReportErrors(const CollectionQuery &query) {

  const QSqlError sql_error = query.lastError();
  if (sql_error.isValid()) {
    qLog(Error) << "Unable to execute collection SQL query:" << sql_error;
    qLog(Error) << "Failed SQL query:" << query.lastQuery();
    qLog(Error) << "Bound SQL values:" << query.boundValues();
    Q_EMIT Error(tr("Unable to execute collection SQL query: %1").arg(sql_error.text()));
    Q_EMIT Error(tr("Failed SQL query: %1").arg(query.lastQuery()));
  }

}

void CollectionBackend::GetAllSongsAsync(const int id) {
  QMetaObject::invokeMethod(this, "GetAllSongs", Qt::QueuedConnection, Q_ARG(int, id));
}

void CollectionBackend::GetAllSongs(const int id) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  SqlQuery q(db);
  q.setForwardOnly(true);
  q.prepare(QStringLiteral("SELECT %1 FROM %2").arg(Song::kRowIdColumnSpec, songs_table_));
  if (!q.exec()) {
    db_->ReportErrors(q);
    Q_EMIT GotSongs(SongList(), id);
    return;
  }

  SongList songs;
  while (q.next()) {
    Song song(source_);
    song.InitFromQuery(q, true);
    songs << song;
  }

  Q_EMIT GotSongs(songs, id);

}

void CollectionBackend::LoadDirectoriesAsync() {
  QMetaObject::invokeMethod(this, &CollectionBackend::LoadDirectories, Qt::QueuedConnection);
}

void CollectionBackend::UpdateTotalSongCountAsync() {
  QMetaObject::invokeMethod(this, &CollectionBackend::UpdateTotalSongCount, Qt::QueuedConnection);
}

void CollectionBackend::UpdateTotalArtistCountAsync() {
  QMetaObject::invokeMethod(this, &CollectionBackend::UpdateTotalArtistCount, Qt::QueuedConnection);
}

void CollectionBackend::UpdateTotalAlbumCountAsync() {
  QMetaObject::invokeMethod(this, &CollectionBackend::UpdateTotalAlbumCount, Qt::QueuedConnection);
}

void CollectionBackend::IncrementPlayCountAsync(const int id) {
  QMetaObject::invokeMethod(this, "IncrementPlayCount", Qt::QueuedConnection, Q_ARG(int, id));
}

void CollectionBackend::IncrementSkipCountAsync(const int id, const float progress) {
  QMetaObject::invokeMethod(this, "IncrementSkipCount", Qt::QueuedConnection, Q_ARG(int, id), Q_ARG(float, progress));
}

void CollectionBackend::ResetPlayStatisticsAsync(const int id, const bool save_tags) {
  QMetaObject::invokeMethod(this, "ResetPlayStatistics", Qt::QueuedConnection, Q_ARG(int, id), Q_ARG(bool, save_tags));
}

void CollectionBackend::ResetPlayStatisticsAsync(const QList<int> &id_list, const bool save_tags) {
  QMetaObject::invokeMethod(this, "ResetPlayStatistics", Qt::QueuedConnection, Q_ARG(QList<int>, id_list), Q_ARG(bool, save_tags));
}

void CollectionBackend::LoadDirectories() {

  const CollectionDirectoryList dirs = GetAllDirectories();

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  for (const CollectionDirectory &dir : dirs) {
    Q_EMIT DirectoryAdded(dir, SubdirsInDirectory(dir.id, db));
  }

}

bool CollectionBackend::ChangeDirPath(const int id, const QString &old_path, const QString &new_path) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());
  ScopedSqlTransaction t(&db);
  if (!t.started()) return false;

  // Do the dirs table
  {
    SqlQuery q(db);
    q.prepare(QStringLiteral("UPDATE %1 SET path=:path WHERE ROWID=:id").arg(dirs_table_));
    q.BindValue(u":path"_s, new_path);
    q.BindValue(u":id"_s, id);
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return false;
    }
  }

  const QByteArray old_url = QUrl::fromLocalFile(old_path).toEncoded();
  const QByteArray new_url = QUrl::fromLocalFile(new_path).toEncoded();

  // SQLite substr() is 1-indexed, so start one character past the old prefix to drop it.
  // The subdirectories table stores plain filesystem paths, while the songs table stores file:// URLs, so each needs its own prefix and offset.
  // The URLs are percent encoded, so their length is the same in SQLite and here.
  const qint64 song_substr_start = old_url.length() + 1;

  // Do the subdirs table (paths are plain filesystem paths)
  {
    // SQLite counts the characters of the old path itself, it counts code points, while QString::length() counts UTF-16 code units, which differ for characters such as emoji.
    SqlQuery q(db);
    q.prepare(QStringLiteral("UPDATE %1 SET path=:path || substr(path, length(:old_path) + 1) WHERE directory_id=:id").arg(subdirs_table_));
    q.BindValue(u":path"_s, new_path);
    q.BindValue(u":old_path"_s, old_path);
    q.BindValue(u":id"_s, id);
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return false;
    }
  }

  // Do the songs table (urls are file:// URLs)
  {
    SqlQuery q(db);
    q.prepare(QStringLiteral("UPDATE %1 SET url=:path || substr(url, %2) WHERE directory_id=:id").arg(songs_table_).arg(song_substr_start));
    q.BindValue(u":path"_s, new_url);
    q.BindValue(u":id"_s, id);
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return false;
    }
  }

  // The CUE sheet path is a plain filesystem path, and the cover URLs are file:// URLs, like the songs URLs.
  // They're only rewritten when they're in the directory, a manually set cover can also be in the image cache, the cover file found for the songs is found again on the next scan, but until then the cover would be missing.
  struct PathColumn {
    QString name;
    QString old_prefix;
    QString new_prefix;
  };
  // The prefixes end with a separator, so only paths in the directory match, the root of a drive on Windows already ends with one, like E:/.
  const auto with_separator = [](const QString &prefix) { return prefix.endsWith(u'/') ? prefix : prefix + u'/'; };
  const QList<PathColumn> path_columns = QList<PathColumn>() << PathColumn{u"cue_path"_s, with_separator(old_path), with_separator(new_path)} << PathColumn{u"art_manual"_s, with_separator(QString::fromLatin1(old_url)), with_separator(QString::fromLatin1(new_url))} << PathColumn{u"art_automatic"_s, with_separator(QString::fromLatin1(old_url)), with_separator(QString::fromLatin1(new_url))};
  for (const PathColumn &path_column : path_columns) {
    SqlQuery q(db);
    q.prepare(QStringLiteral("UPDATE %1 SET %2=:new_prefix || substr(%2, length(:old_prefix) + 1) WHERE directory_id=:id AND substr(%2, 1, length(:old_prefix))=:old_prefix").arg(songs_table_, path_column.name));
    q.BindValue(u":new_prefix"_s, path_column.new_prefix);
    q.BindValue(u":old_prefix"_s, path_column.old_prefix);
    q.BindValue(u":id"_s, id);
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return false;
    }
  }

  return t.Commit();

}

CollectionDirectoryList CollectionBackend::GetAllDirectories() {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  CollectionDirectoryList ret;

  SqlQuery q(db);
  q.prepare(QStringLiteral("SELECT ROWID, path FROM %1").arg(dirs_table_));
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return ret;
  }

  while (q.next()) {
    CollectionDirectory dir;
    dir.id = q.value(0).toInt();
    dir.path = q.value(1).toString();

    ret << dir;
  }
  return ret;

}

CollectionSubdirectoryList CollectionBackend::SubdirsInDirectory(const int id) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db = db_->Connect();
  return SubdirsInDirectory(id, db);

}

CollectionSubdirectoryList CollectionBackend::SubdirsInDirectory(const int id, QSqlDatabase &db) {

  SqlQuery q(db);
  q.prepare(QStringLiteral("SELECT path, mtime FROM %1 WHERE directory_id = :dir").arg(subdirs_table_));
  q.BindValue(u":dir"_s, id);
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return CollectionSubdirectoryList();
  }

  CollectionSubdirectoryList subdirs;
  while (q.next()) {
    CollectionSubdirectory subdir;
    subdir.directory_id = id;
    subdir.path = q.value(0).toString();
    subdir.mtime = q.value(1).toLongLong();
    subdirs << subdir;
  }

  return subdirs;

}

void CollectionBackend::UpdateTotalSongCount() {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  SqlQuery q(db);
  q.prepare(QStringLiteral("SELECT COUNT(*) FROM %1 WHERE unavailable = 0").arg(songs_table_));
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return;
  }
  if (!q.next()) {
    db_->ReportErrors(q);
    return;
  }

  Q_EMIT TotalSongCountUpdated(q.value(0).toInt());

}

void CollectionBackend::UpdateTotalArtistCount() {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  SqlQuery q(db);
  q.prepare(QStringLiteral("SELECT COUNT(DISTINCT artist) FROM %1 WHERE unavailable = 0").arg(songs_table_));
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return;
  }
  if (!q.next()) {
    db_->ReportErrors(q);
    return;
  }

  Q_EMIT TotalArtistCountUpdated(q.value(0).toInt());

}

void CollectionBackend::UpdateTotalAlbumCount() {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  SqlQuery q(db);
  q.prepare(QStringLiteral("SELECT COUNT(*) FROM (SELECT DISTINCT effective_albumartist, album FROM %1 WHERE unavailable = 0)").arg(songs_table_));
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return;
  }
  if (!q.next()) {
    db_->ReportErrors(q);
    return;
  }

  Q_EMIT TotalAlbumCountUpdated(q.value(0).toInt());

}

void CollectionBackend::AddDirectoryAsync(const QString &path) {
  QMetaObject::invokeMethod(this, "AddDirectory", Qt::QueuedConnection, Q_ARG(QString, path));
}

void CollectionBackend::AddDirectory(const QString &path) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  {
    SqlQuery q(db);
    q.prepare(QStringLiteral("SELECT ROWID FROM %1 WHERE path = :path").arg(dirs_table_));
    q.BindValue(u":path"_s, path);
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
    if (q.next()) {
      return;
    }
  }

  SqlQuery q(db);
  q.prepare(QStringLiteral("INSERT INTO %1 (path, subdirs) VALUES (:path, 1)").arg(dirs_table_));
  q.BindValue(u":path"_s, path);
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return;
  }

  CollectionDirectory dir;
  dir.path = path;
  dir.id = q.lastInsertId().toInt();

  Q_EMIT DirectoryAdded(dir, CollectionSubdirectoryList());

}

void CollectionBackend::RemoveDirectoryAsync(const CollectionDirectory &dir) {
  QMetaObject::invokeMethod(this, "RemoveDirectory", Qt::QueuedConnection, Q_ARG(CollectionDirectory, dir));
}

void CollectionBackend::RemoveDirectory(const CollectionDirectory &dir) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  // The directory can be removed again before it's known that it was removed, like when the settings are saved twice, and another directory added since then can have its ID, so it's only removed when it still has the path.
  {
    SqlQuery q(db);
    q.prepare(QStringLiteral("SELECT ROWID FROM %1 WHERE ROWID = :id AND path = :path").arg(dirs_table_));
    q.BindValue(u":id"_s, dir.id);
    q.BindValue(u":path"_s, dir.path);
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
    if (!q.next()) {
      qLog(Debug) << "Collection directory" << dir.path << "with ID" << dir.id << "was already removed";
      return;
    }
  }

  // The songs are deleted in the same transaction as the directory, otherwise the songs are lost when the directory can't be removed, or kept without a directory when the songs can't be deleted.
  ScopedSqlTransaction transaction(&db);
  if (!transaction.started()) return;

  // Remove songs first
  const SongList songs = FindSongsInDirectory(dir.id);
  {
    SqlQuery q(db);
    q.prepare(QStringLiteral("DELETE FROM %1 WHERE directory_id = :id").arg(songs_table_));
    q.BindValue(u":id"_s, dir.id);
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
    // The songs could not be read, so they can't be reported as deleted.
    if (q.numRowsAffected() != songs.count()) {
      qLog(Error) << "Could not remove collection directory" << dir.path << "since its songs could not be read";
      return;
    }
  }

  // Delete the subdirs that were in this directory
  {
    SqlQuery q(db);
    q.prepare(QStringLiteral("DELETE FROM %1 WHERE directory_id = :id").arg(subdirs_table_));
    q.BindValue(u":id"_s, dir.id);
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
  }

  // Now remove the directory itself
  {
    SqlQuery q(db);
    q.prepare(QStringLiteral("DELETE FROM %1 WHERE ROWID = :id").arg(dirs_table_));
    q.BindValue(u":id"_s, dir.id);
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
  }

  if (!transaction.Commit()) return;

  if (!songs.isEmpty()) Q_EMIT SongsDeleted(songs);
  Q_EMIT DirectoryDeleted(dir);

  if (!songs.isEmpty()) {
    UpdateTotalSongCountAsync();
    UpdateTotalArtistCountAsync();
    UpdateTotalAlbumCountAsync();
  }

}

SongList CollectionBackend::FindSongsInDirectory(const int id) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  SqlQuery q(db);
  q.prepare(QStringLiteral("SELECT %1 FROM %2 WHERE directory_id = :directory_id").arg(Song::kRowIdColumnSpec, songs_table_));
  q.BindValue(u":directory_id"_s, id);
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return SongList();
  }

  SongList ret;
  while (q.next()) {
    Song song(source_);
    song.InitFromQuery(q, true);
    ret << song;
  }
  return ret;

}

SongList CollectionBackend::SongsWithMissingFingerprint(const int id) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  SqlQuery q(db);
  q.prepare(QStringLiteral("SELECT %1 FROM %2 WHERE directory_id = :directory_id AND unavailable = 0 AND (fingerprint IS NULL OR fingerprint = '')").arg(Song::kRowIdColumnSpec, songs_table_));
  q.BindValue(u":directory_id"_s, id);
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return SongList();
  }

  SongList ret;
  while (q.next()) {
    Song song(source_);
    song.InitFromQuery(q, true);
    ret << song;
  }
  return ret;

}

SongList CollectionBackend::SongsWithMissingLoudnessCharacteristics(const int id) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  SqlQuery q(db);
  q.prepare(QStringLiteral("SELECT %1 FROM %2 WHERE directory_id = :directory_id AND unavailable = 0 AND (ebur128_loudness_range_lu IS NULL OR (ebur128_integrated_loudness_lufs IS NULL AND ebur128_loudness_range_lu >= 0))").arg(Song::kRowIdColumnSpec, songs_table_));
  q.BindValue(u":directory_id"_s, id);
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return SongList();
  }

  SongList ret;
  while (q.next()) {
    Song song(source_);
    song.InitFromQuery(q, true);
    ret << song;
  }
  return ret;

}

void CollectionBackend::SongPathChanged(const Song &song, const QFileInfo &new_file, const std::optional<int> new_collection_directory_id) {

  // The song was taken when the organize job was set up, which can be long ago, the song in the collection can have been changed since then, like when it was played or analyzed while the files were moved.
  // So only the path of the song in the collection is changed, the lock is held until it's updated.
  QMutexLocker l(db_->Mutex());
  // The file is moved already, also if the song isn't in the collection anymore.
  const QUrl new_url = QUrl::fromLocalFile(QDir::cleanPath(new_file.filePath()));
  if (new_url != song.url()) {
    Q_EMIT SongsMoved(QMap<QUrl, QUrl>{{song.url(), new_url}});
  }
  Song updated_song = song;
  if (song.id() != -1) {
    updated_song = GetSongById(song.id());
    if (!updated_song.is_valid()) return;
    // The scan could have marked it unavailable when the original file was moved, it's at the new path.
    updated_song.set_unavailable(false);
  }
  updated_song.set_source(source_);
  updated_song.set_url(new_url);
  updated_song.set_basefilename(new_file.fileName());
  updated_song.InitArtManual();
  if (updated_song.is_linked_collection_song() && new_collection_directory_id) {
    updated_song.set_directory_id(new_collection_directory_id.value());
  }

  AddOrUpdateSongs(SongList() << updated_song);

}

void CollectionBackend::AddOrUpdateSubdirs(const CollectionSubdirectoryList &subdirs) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  // Prepare the queries once, and only bind the values for each subdirectory.
  SqlQuery q_dir_path(db);
  q_dir_path.prepare(QStringLiteral("SELECT path FROM %1 WHERE ROWID = :id").arg(dirs_table_));
  SqlQuery q_exists(db);
  q_exists.prepare(QStringLiteral("SELECT ROWID FROM %1 WHERE directory_id = :id AND path = :path").arg(subdirs_table_));
  SqlQuery q_update(db);
  q_update.prepare(QStringLiteral("UPDATE %1 SET mtime = :mtime WHERE directory_id = :id AND path = :path").arg(subdirs_table_));
  SqlQuery q_insert(db);
  q_insert.prepare(QStringLiteral("INSERT INTO %1 (directory_id, path, mtime) VALUES (:id, :path, :mtime)").arg(subdirs_table_));

  // Subdirectories are usually added in batches from the same directory, so remember the directory paths, the path is null when the directory doesn't exist.
  QHash<int, QString> directory_paths;

  ScopedSqlTransaction transaction(&db);
  if (!transaction.started()) return;
  for (const CollectionSubdirectory &subdir : subdirs) {

    // A scan can finish after the directory is removed, then the subdirectories would be added for a directory which doesn't exist.
    // The directory IDs are also reused, so another directory added before the scan finishes can have the same ID, the subdirectories would then be added for that directory.
    // The subdirectories are found from the directory path, so they're only added when they're in the path of the directory with the ID.
    QHash<int, QString>::const_iterator directory_it = directory_paths.constFind(subdir.directory_id);
    if (directory_it == directory_paths.constEnd()) {
      q_dir_path.BindValue(u":id"_s, subdir.directory_id);
      if (!q_dir_path.Exec()) {
        db_->ReportErrors(q_dir_path);
        return;
      }
      directory_it = directory_paths.insert(subdir.directory_id, q_dir_path.next() ? q_dir_path.value(0).toString() : QString());
      q_dir_path.finish();
    }
    if (directory_it.value().isNull() || !Utilities::PathInDirectory(subdir.path, directory_it.value())) continue;

    // See if this subdirectory already exists in the database
    q_exists.BindValue(u":id"_s, subdir.directory_id);
    q_exists.BindValue(u":path"_s, subdir.path);
    if (!q_exists.Exec()) {
      db_->ReportErrors(q_exists);
      return;
    }
    const bool exists = q_exists.next();
    q_exists.finish();

    SqlQuery &q = exists ? q_update : q_insert;
    q.BindValue(u":mtime"_s, subdir.mtime);
    q.BindValue(u":id"_s, subdir.directory_id);
    q.BindValue(u":path"_s, subdir.path);
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
  }

  transaction.Commit();

}

void CollectionBackend::DeleteSubdirs(const CollectionSubdirectoryList &subdirs) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  SqlQuery q(db);
  q.prepare(QStringLiteral("DELETE FROM %1 WHERE directory_id = :id AND path = :path").arg(subdirs_table_));

  ScopedSqlTransaction transaction(&db);
  if (!transaction.started()) return;
  for (const CollectionSubdirectory &subdir : subdirs) {
    q.BindValue(u":id"_s, subdir.directory_id);
    q.BindValue(u":path"_s, subdir.path);
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
  }

  transaction.Commit();

}

SongList CollectionBackend::GetAllSongs() {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  SqlQuery q(db);
  q.prepare(QStringLiteral("SELECT %1 FROM %2").arg(Song::kRowIdColumnSpec, songs_table_));
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return SongList();
  }

  SongList songs;
  while (q.next()) {
    Song song;
    song.InitFromQuery(q, true);
    songs << song;
  }
  return songs;

}

void CollectionBackend::AddOrUpdateSongsAsync(const SongList &songs) {
  QMetaObject::invokeMethod(this, "AddOrUpdateSongs", Qt::QueuedConnection, Q_ARG(SongList, songs));
}

void CollectionBackend::AddOrUpdateSongs(const SongList &songs) {

  AddOrUpdateSongsInternal(songs, QHash<int, Song>());

}

// Like AddOrUpdateSongs(), for songs read by a scan, previous_songs are the songs in the collection which the updated songs were made from.
// The user set data changed in the collection since then, for example the play count while the song was played during the scan, is kept.
void CollectionBackend::AddOrUpdateScannedSongs(const SongList &songs, const SongList &previous_songs) {

  QHash<int, Song> previous_songs_by_id;
  for (const Song &previous_song : previous_songs) {
    if (previous_song.id() != -1) previous_songs_by_id.insert(previous_song.id(), previous_song);
  }

  AddOrUpdateSongsInternal(songs, previous_songs_by_id);

}

// The names of the streaming services are shown as they are written, the collection and devices are common words, so they are in lower case.
QString CollectionBackend::UpdateTaskName() const {

  const bool lower_case = source_ == Song::Source::Collection || source_ == Song::Source::Device;
  return tr("Updating %1 database.").arg(lower_case ? Song::TextForSource(source_) : Song::DescriptionForSource(source_));

}

// previous_songs are the songs which updated songs were made from, by song ID, the user set data changed in the database since then is kept.
void CollectionBackend::AddOrUpdateSongsInternal(const SongList &songs, const QHash<int, Song> &previous_songs) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  CollectionTask task(task_manager_, UpdateTaskName());
  ScopedSqlTransaction transaction(&db);
  if (!transaction.started()) return;

  SongList added_songs;
  SongList changed_songs;
  SongList deleted_songs;
  QMap<QUrl, QUrl> moved_songs_urls;

  // Prepare the queries once, and only bind the values for each song.
  SqlQuery q_check_dir(db);
  if (!dirs_table_.isEmpty()) {
    q_check_dir.prepare(QStringLiteral("SELECT ROWID FROM %1 WHERE ROWID = :id").arg(dirs_table_));
  }
  SqlQuery q_song_exists(db);
  q_song_exists.prepare(QStringLiteral("SELECT ROWID FROM %1 WHERE ROWID = :id").arg(songs_table_));
  SqlQuery q_current_song(db);
  if (!previous_songs.isEmpty()) {
    q_current_song.prepare(QStringLiteral("SELECT %1 FROM %2 WHERE ROWID = :id").arg(Song::kRowIdColumnSpec, songs_table_));
  }
  SqlQuery q_find_url(db);
  // The CUE sheet is matched too, the media file of a CUE sheet can also have a song for the whole media file, for example while the CUE sheet can't be read, which starts at the same position as the first CUE song.
  q_find_url.prepare(QStringLiteral("SELECT %1 FROM %2 WHERE (url = :url1 OR url = :url2 OR url = :url3 OR url = :url4) AND beginning = :beginning AND IFNULL(cue_path, '') = :cue_path ORDER BY unavailable ASC LIMIT 1").arg(Song::kRowIdColumnSpec, songs_table_));
  SqlQuery q_find_other_url(db);
  q_find_other_url.prepare(QStringLiteral("SELECT %1 FROM %2 WHERE (url = :url1 OR url = :url2 OR url = :url3 OR url = :url4) AND beginning = :beginning AND IFNULL(cue_path, '') = :cue_path AND ROWID != :id").arg(Song::kRowIdColumnSpec, songs_table_));
  SqlQuery q_delete(db);
  q_delete.prepare(QStringLiteral("DELETE FROM %1 WHERE ROWID = :id").arg(songs_table_));
  SqlQuery q_update(db);
  q_update.prepare(QStringLiteral("UPDATE %1 SET %2 WHERE ROWID = :id").arg(songs_table_, Song::kUpdateSpec));
  SqlQuery q_insert(db);
  q_insert.prepare(QStringLiteral("INSERT INTO %1 (%2) VALUES (%3)").arg(songs_table_, Song::kColumnSpec, Song::kBindSpec));

  // Songs are usually added in batches from the same directory, so remember which directories exist.
  QHash<int, bool> directory_exists;

  QSet<int> updated_song_ids;
  for (const Song &song : songs) {
    if (song.id() != -1) updated_song_ids.insert(song.id());
  }

  // A song which is moved to the path of another song, like when a file is overwritten by organizing, replaces it, otherwise the URL of the song is not unique, and the song can't be updated.
  // The other song's file was replaced, or it's an unavailable song for a file which is gone.
  // When the other song is updated too, like when two files are swapped, it isn't removed.
  const auto delete_songs_with_url = [this, &q_find_other_url, &q_delete, &updated_song_ids, &deleted_songs](const Song &song) {
    q_find_other_url.BindValue(u":url1"_s, song.url().toString());
    q_find_other_url.BindValue(u":url2"_s, song.url().toString(QUrl::FullyEncoded));
    q_find_other_url.BindValue(u":url3"_s, song.url().toEncoded(QUrl::FullyDecoded));
    q_find_other_url.BindValue(u":url4"_s, song.url().toEncoded(QUrl::FullyEncoded));
    q_find_other_url.BindValue(u":beginning"_s, song.beginning_nanosec());
    // Not a null string, which would be bound as NULL.
    q_find_other_url.BindValue(u":cue_path"_s, song.has_cue() ? song.cue_path() : u""_s);
    q_find_other_url.BindValue(u":id"_s, song.id());
    if (!q_find_other_url.Exec()) {
      db_->ReportErrors(q_find_other_url);
      return false;
    }
    SongList other_songs;
    while (q_find_other_url.next()) {
      Song other_song(source_);
      other_song.InitFromQuery(q_find_other_url, true);
      if (!updated_song_ids.contains(other_song.id())) other_songs << other_song;
    }
    q_find_other_url.finish();
    for (const Song &other_song : std::as_const(other_songs)) {
      q_delete.BindValue(u":id"_s, other_song.id());
      if (!q_delete.Exec()) {
        db_->ReportErrors(q_delete);
        return false;
      }
      deleted_songs << other_song;
    }
    return true;
  };

  const auto update_song = [this, &q_update](const Song &song_to_update) {
    song_to_update.BindToQuery(&q_update);
    q_update.BindValue(u":id"_s, song_to_update.id());
    if (!q_update.Exec()) {
      db_->ReportErrors(q_update);
      return false;
    }
    return true;
  };

  // A query failing for one song only skips that song, otherwise the transaction is rolled back, and all the songs of the batch are lost.
  // SQLite normally only rolls back the failed statement, but for some errors, like when the disk is full, it rolls back the transaction, then stop, the songs before it were not saved.
  for (const Song &song : songs) {

    // Do a sanity check first - make sure the song's directory still exists
    // This is to fix a possible race condition when a directory is removed while CollectionWatcher is scanning it.
    if (!dirs_table_.isEmpty()) {
      QHash<int, bool>::const_iterator directory_it = directory_exists.constFind(song.directory_id());
      if (directory_it == directory_exists.constEnd()) {
        q_check_dir.BindValue(u":id"_s, song.directory_id());
        if (!q_check_dir.Exec()) {
          db_->ReportErrors(q_check_dir);
          if (!transaction.active()) return;
          continue;
        }
        directory_it = directory_exists.insert(song.directory_id(), q_check_dir.next());
        q_check_dir.finish();
      }

      if (!directory_it.value()) continue;

    }

    if (song.id() != -1) {  // This song exists in the DB.

      Song updated_song = song;
      QUrl current_url = song.url();

      QHash<int, Song>::const_iterator previous_song_it = previous_songs.constFind(song.id());
      if (previous_song_it == previous_songs.constEnd()) {
        // Make sure it still exists
        q_song_exists.BindValue(u":id"_s, song.id());
        if (!q_song_exists.Exec()) {
          db_->ReportErrors(q_song_exists);
          if (!transaction.active()) return;
          continue;
        }
        const bool song_exists = q_song_exists.next();
        q_song_exists.finish();
        if (!song_exists) continue;
      }
      else {
        // The song was made from the previous song, which can be from long ago, a scan only updates the songs when it's finished.
        // The current song is read in this transaction, so changes made since then, for example playing the song during the scan, are not reverted.
        q_current_song.BindValue(u":id"_s, song.id());
        if (!q_current_song.Exec()) {
          db_->ReportErrors(q_current_song);
          if (!transaction.active()) return;
          continue;
        }
        Song current_song(source_);
        if (q_current_song.next()) {
          current_song.InitFromQuery(q_current_song, true);
        }
        q_current_song.finish();
        if (!current_song.is_valid()) continue;
        // The song was moved during the scan, for example by organize, the scan would change it back to the old path, where the file doesn't exist anymore.
        // The file at the new path is found by the next scan.
        if (current_song.url() != previous_song_it.value().url() && current_song.url() != song.url()) {
          qLog(Debug) << "Not updating song" << song.id() << "from" << previous_song_it.value().url() << "since it was moved to" << current_song.url() << "during the scan";
          continue;
        }
        current_url = current_song.url();
        updated_song.MergeUserSetDataChangedSince(previous_song_it.value(), current_song);
        KeepCompilationDetected(updated_song, current_song);
      }

      if (!delete_songs_with_url(updated_song)) {
        if (!transaction.active()) return;
        continue;
      }

      // Update
      if (!update_song(updated_song)) {
        if (!transaction.active()) return;
        continue;
      }

      changed_songs << updated_song;
      if (current_url != updated_song.url()) {
        moved_songs_urls.insert(current_url, updated_song.url());
      }

      continue;

    }
    else if (!song.song_id().isEmpty()) {  // Song has a unique id, check if the song exists.

      // Get the previous song data first
      Song old_song(GetSongBySongId(song.song_id(), db));

      if (old_song.is_valid() && old_song.id() != -1) {

        // The service doesn't have what the user set, like the manual cover, so it's kept.
        Song new_song = song;
        new_song.set_id(old_song.id());
        new_song.MergeUserSetData(old_song, true, true);

        // Update
        if (!update_song(new_song)) {
          if (!transaction.active()) return;
          continue;
        }

        changed_songs << new_song;

        continue;
      }
    }
    else {
      // Local/device song without a unique song ID: guard against inserting a duplicate URL.
      // The callers (collection watcher / organize) are responsible for setting the id when a song already exists,
      // but a missed match (different directory_id, Unicode NFC/NFD normalization, or a scan racing a not-yet-committed insert) would otherwise insert a second row for a URL that is already present,
      // and there is no UNIQUE(url) constraint to catch it.
      // Match by url and beginning (so distinct CUE tracks sharing one file are kept apart) and include unavailable rows, so a returning file restores its existing row instead of being duplicated.
      Song existing_song(source_);
      q_find_url.BindValue(u":url1"_s, song.url().toString());
      q_find_url.BindValue(u":url2"_s, song.url().toString(QUrl::FullyEncoded));
      q_find_url.BindValue(u":url3"_s, song.url().toEncoded(QUrl::FullyDecoded));
      q_find_url.BindValue(u":url4"_s, song.url().toEncoded(QUrl::FullyEncoded));
      q_find_url.BindValue(u":beginning"_s, song.beginning_nanosec());
      // Not a null string, which would be bound as NULL.
      q_find_url.BindValue(u":cue_path"_s, song.has_cue() ? song.cue_path() : u""_s);
      if (!q_find_url.Exec()) {
        db_->ReportErrors(q_find_url);
        if (!transaction.active()) return;
        continue;
      }
      if (q_find_url.next()) {
        existing_song.InitFromQuery(q_find_url, true);
      }
      q_find_url.finish();
      if (existing_song.is_valid() && existing_song.id() != -1) {
        Song new_song = song;
        new_song.set_id(existing_song.id());
        // Don't lose user data: a missed match means the incoming song carries freshly-read (zeroed) statistics.
        new_song.MergeUserSetData(existing_song, true, true);
        KeepCompilationDetected(new_song, existing_song);
        if (!update_song(new_song)) {
          if (!transaction.active()) return;
          continue;
        }
        changed_songs << new_song;
        continue;
      }
    }

    // Create new song

    // Insert the row and create a new ID
    song.BindToQuery(&q_insert);
    if (!q_insert.Exec()) {
      db_->ReportErrors(q_insert);
      if (!transaction.active()) return;
      continue;
    }
    // Get the new ID
    const int id = q_insert.lastInsertId().toInt();

    if (id == -1) continue;

    Song song_copy(song);
    song_copy.set_id(id);
    added_songs << song_copy;

  }

  if (!transaction.Commit()) return;

  if (!moved_songs_urls.isEmpty()) Q_EMIT SongsMoved(moved_songs_urls);
  if (!deleted_songs.isEmpty()) Q_EMIT SongsDeleted(deleted_songs);
  if (!added_songs.isEmpty()) Q_EMIT SongsAdded(added_songs);
  if (!changed_songs.isEmpty()) Q_EMIT SongsChanged(changed_songs);

  UpdateTotalSongCountAsync();
  UpdateTotalArtistCountAsync();
  UpdateTotalAlbumCountAsync();

}

// Whether the song is in a compilation isn't read from the file, it's detected by CompilationsNeedUpdating() when the whole scan is finished, until then the song would be shown outside of the compilation.
// It's not kept when the album was changed or removed, songs without an album are ignored by CompilationsNeedUpdating(), so it would never be cleared.
void CollectionBackend::KeepCompilationDetected(Song &scanned_song, const Song &current_song) {

  if (current_song.compilation_detected() && !scanned_song.album().isEmpty() && scanned_song.album() == current_song.album()) {
    scanned_song.set_compilation_detected(true);
  }

}

void CollectionBackend::UpdateEditedSongsAsync(const SongList &songs, const SongList &previous_songs) {
  QMetaObject::invokeMethod(this, "UpdateEditedSongs", Qt::QueuedConnection, Q_ARG(SongList, songs), Q_ARG(SongList, previous_songs));
}

void CollectionBackend::UpdateEditedSongs(const SongList &songs, const SongList &previous_songs) {

  QHash<int, Song> previous_songs_by_id;
  for (const Song &previous_song : previous_songs) {
    if (previous_song.id() != -1) previous_songs_by_id.insert(previous_song.id(), previous_song);
  }

  // The lock is held until the songs are updated, so they are not changed after they are read here.
  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  SongList updated_songs;
  updated_songs.reserve(songs.count());
  for (const Song &song : songs) {
    const Song current_song = GetSongById(song.id(), db);
    // The song was deleted from the collection while it was edited.
    if (!current_song.is_valid()) continue;
    Song updated_song = song;
    const QHash<int, Song>::const_iterator previous_song_it = previous_songs_by_id.constFind(song.id());
    if (previous_song_it != previous_songs_by_id.constEnd()) {
      KeepChangesWhileEdited(updated_song, previous_song_it.value(), current_song);
    }
    updated_songs << updated_song;
  }

  if (!updated_songs.isEmpty()) {
    AddOrUpdateSongs(updated_songs);
  }

}

void CollectionBackend::KeepChangesWhileEdited(Song &edited_song, const Song &previous_song, const Song &current_song) {

  // These are not edited.
  edited_song.set_url(current_song.url());
  edited_song.set_basefilename(current_song.basefilename());
  edited_song.set_directory_id(current_song.directory_id());
  edited_song.set_unavailable(current_song.unavailable());
  edited_song.set_fingerprint(current_song.fingerprint());
  edited_song.set_ebur128_integrated_loudness_lufs(current_song.ebur128_integrated_loudness_lufs());
  edited_song.set_ebur128_loudness_range_lu(current_song.ebur128_loudness_range_lu());
  edited_song.set_ebur128_analysis_failed(current_song.ebur128_analysis_failed());
  edited_song.set_compilation_detected(current_song.compilation_detected());
  edited_song.set_compilation_on(current_song.compilation_on());
  edited_song.set_compilation_off(current_song.compilation_off());

  if (edited_song.playcount() == previous_song.playcount()) {
    edited_song.set_playcount(current_song.playcount());
  }
  if (edited_song.skipcount() == previous_song.skipcount()) {
    edited_song.set_skipcount(current_song.skipcount());
  }
  // A song which was never played can have both 0 and -1.
  if (std::max<qint64>(0, edited_song.lastplayed()) == std::max<qint64>(0, previous_song.lastplayed())) {
    edited_song.set_lastplayed(current_song.lastplayed());
  }

  if (edited_song.rating() == previous_song.rating()) {
    edited_song.set_rating(current_song.rating());
  }

  if (edited_song.IsArtEqual(previous_song)) {
    edited_song.set_art_embedded(current_song.art_embedded());
    edited_song.set_art_automatic(current_song.art_automatic());
    // Setting another automatic cover clears its modification time.
    edited_song.set_art_automatic_mtime(current_song.art_automatic_mtime());
    edited_song.set_art_manual(current_song.art_manual());
    edited_song.set_art_unset(current_song.art_unset());
  }

  // The editor preselects where to store lyrics which are not stored anywhere, so without lyrics that's not a change.
  const auto lyrics_edited = [](const QString &lyrics, const Song::StorageType storage_type, const QString &previous_lyrics, const Song::StorageType previous_storage_type) {
    if (lyrics.isEmpty() && previous_lyrics.isEmpty() && previous_storage_type == Song::StorageType::None) return false;
    return lyrics != previous_lyrics || storage_type != previous_storage_type;
  };
  if (!lyrics_edited(edited_song.lyrics(), edited_song.lyrics_storage_type(), previous_song.lyrics(), previous_song.lyrics_storage_type())) {
    edited_song.set_lyrics(current_song.lyrics());
    edited_song.set_lyrics_storage_type(current_song.lyrics_storage_type());
  }
  if (!lyrics_edited(edited_song.synced_lyrics(), edited_song.synced_lyrics_storage_type(), previous_song.synced_lyrics(), previous_song.synced_lyrics_storage_type())) {
    edited_song.set_synced_lyrics(current_song.synced_lyrics());
    edited_song.set_synced_lyrics_storage_type(current_song.synced_lyrics_storage_type());
    edited_song.set_lrc_mtime(current_song.lrc_mtime());
  }

}

void CollectionBackend::UpdateSongsBySongIDAsync(const SongMap &new_songs, const bool delete_missing_songs) {
  QMetaObject::invokeMethod(this, "UpdateSongsBySongID", Qt::QueuedConnection, Q_ARG(SongMap, new_songs), Q_ARG(bool, delete_missing_songs));
}

// Adds and updates the songs by song ID, and deletes the songs not in new_songs, unless delete_missing_songs is false, which is used when some of the songs could not be fetched.
void CollectionBackend::UpdateSongsBySongID(const SongMap &new_songs, const bool delete_missing_songs) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  CollectionTask task(task_manager_, UpdateTaskName());
  ScopedSqlTransaction transaction(&db);
  if (!transaction.started()) return;

  SongList added_songs;
  SongList changed_songs;
  SongList deleted_songs;

  SongMap old_songs;
  {
    CollectionQuery query(db, songs_table_);
    if (!ExecCollectionQuery(&query, old_songs)) {
      ReportErrors(query);
      return;
    }
  }

  // Add or update songs.
  const QList new_songs_list = new_songs.values();
  for (const Song &new_song : new_songs_list) {
    const SongMap::const_iterator old_song_it = old_songs.constFind(new_song.song_id());
    if (old_song_it != old_songs.constEnd()) {

      const Song &old_song = old_song_it.value();

      // The service doesn't have what the user set, like the manual cover, so it's kept, otherwise it's cleared, and the song looks changed each time.
      Song updated_song(new_song);
      updated_song.set_id(old_song.id());
      updated_song.MergeUserSetData(old_song, true, true);

      if (!updated_song.IsAllMetadataEqual(old_song) || !updated_song.IsFingerprintEqual(old_song) || !updated_song.IsStoredFileInfoEqual(old_song)) {  // Update existing song.

        {
          SqlQuery q(db);
          q.prepare(QStringLiteral("UPDATE %1 SET %2 WHERE ROWID = :id").arg(songs_table_, Song::kUpdateSpec));
          updated_song.BindToQuery(&q);
          q.BindValue(u":id"_s, old_song.id());
          if (!q.Exec()) {
            db_->ReportErrors(q);
            return;
          }
        }

        changed_songs << updated_song;

      }

    }
    else {  // Add new song
      int id = -1;
      {
        SqlQuery q(db);
        q.prepare(QStringLiteral("INSERT INTO %1 (%2) VALUES (%3)").arg(songs_table_, Song::kColumnSpec, Song::kBindSpec));
        new_song.BindToQuery(&q);
        if (!q.Exec()) {
          db_->ReportErrors(q);
          return;
        }
        // Get the new ID
        id = q.lastInsertId().toInt();
      }

      if (id == -1) return;

      Song new_song_copy(new_song);
      new_song_copy.set_id(id);
      added_songs << new_song_copy;
    }
  }

  // Delete songs, unless some of the songs could not be fetched, then the songs missing from new_songs can still exist.
  const QList old_songs_list = delete_missing_songs ? old_songs.values() : QList<Song>();
  for (const Song &old_song : old_songs_list) {
    if (!new_songs.contains(old_song.song_id())) {
      {
        SqlQuery q(db);
        q.prepare(QStringLiteral("DELETE FROM %1 WHERE ROWID = :id").arg(songs_table_));
        q.BindValue(u":id"_s, old_song.id());
        if (!q.Exec()) {
          db_->ReportErrors(q);
          return;
        }
      }
      deleted_songs << old_song;
    }
  }

  if (!transaction.Commit()) return;

  if (!deleted_songs.isEmpty()) Q_EMIT SongsDeleted(deleted_songs);
  if (!added_songs.isEmpty()) Q_EMIT SongsAdded(added_songs);
  if (!changed_songs.isEmpty()) Q_EMIT SongsChanged(changed_songs);

  UpdateTotalSongCountAsync();
  UpdateTotalArtistCountAsync();
  UpdateTotalAlbumCountAsync();

}

void CollectionBackend::UpdateMTimesOnly(const SongList &songs) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  // Only the songs which still have the URL the scan found are changed, a song which was moved during the scan has another file.
  SqlQuery q(db);
  q.prepare(QStringLiteral("UPDATE %1 SET mtime = :mtime WHERE ROWID = :id AND url IN (:url1, :url2, :url3, :url4)").arg(songs_table_));

  ScopedSqlTransaction transaction(&db);
  if (!transaction.started()) return;
  for (const Song &song : songs) {
    q.BindValue(u":mtime"_s, song.mtime());
    q.BindValue(u":id"_s, song.id());
    q.BindValue(u":url1"_s, song.url().toString());
    q.BindValue(u":url2"_s, song.url().toString(QUrl::FullyEncoded));
    q.BindValue(u":url3"_s, song.url().toEncoded(QUrl::FullyDecoded));
    q.BindValue(u":url4"_s, song.url().toEncoded(QUrl::FullyEncoded));
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
  }
  transaction.Commit();

}

void CollectionBackend::DeleteSongsAsync(const SongList &songs) {
  QMetaObject::invokeMethod(this, "DeleteSongs", Qt::QueuedConnection, Q_ARG(SongList, songs));
}

void CollectionBackend::DeleteSongs(const SongList &songs) {

  DeleteSongsInternal(songs, false);

}

void CollectionBackend::DeleteMissingSongs(const SongList &songs) {

  DeleteSongsInternal(songs, true);

}

void CollectionBackend::DeleteSongsInternal(const SongList &songs, const bool only_with_same_url) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  SqlQuery q(db);
  if (only_with_same_url) {
    q.prepare(QStringLiteral("DELETE FROM %1 WHERE ROWID = :id AND url IN (:url1, :url2, :url3, :url4)").arg(songs_table_));
  }
  else {
    q.prepare(QStringLiteral("DELETE FROM %1 WHERE ROWID = :id").arg(songs_table_));
  }

  SongList deleted_songs;
  ScopedSqlTransaction transaction(&db);
  if (!transaction.started()) return;
  for (const Song &song : songs) {
    q.BindValue(u":id"_s, song.id());
    if (only_with_same_url) {
      q.BindValue(u":url1"_s, song.url().toString());
      q.BindValue(u":url2"_s, song.url().toString(QUrl::FullyEncoded));
      q.BindValue(u":url3"_s, song.url().toEncoded(QUrl::FullyDecoded));
      q.BindValue(u":url4"_s, song.url().toEncoded(QUrl::FullyEncoded));
    }
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
    if (!only_with_same_url || q.numRowsAffected() > 0) {
      deleted_songs << song;
    }
  }

  if (!transaction.Commit()) return;

  if (only_with_same_url && deleted_songs.isEmpty()) return;

  Q_EMIT SongsDeleted(deleted_songs);

  UpdateTotalSongCountAsync();
  UpdateTotalArtistCountAsync();
  UpdateTotalAlbumCountAsync();

}

void CollectionBackend::DeleteSongsOfAlbums(const SongList &songs) {

  QStringList album_ids;
  for (const Song &song : songs) {
    if (!song.album_id().isEmpty() && !album_ids.contains(song.album_id())) {
      album_ids << song.album_id();
    }
  }

  const SongList album_songs = GetSongsByColumnValues(u"album_id"_s, album_ids);
  if (!album_songs.isEmpty()) {
    DeleteSongs(album_songs);
  }

}

void CollectionBackend::DeleteSongsOfArtists(const SongList &songs) {

  QStringList artist_ids;
  for (const Song &song : songs) {
    if (!song.artist_id().isEmpty() && !artist_ids.contains(song.artist_id())) {
      artist_ids << song.artist_id();
    }
  }

  const SongList artist_songs = GetSongsByColumnValues(u"artist_id"_s, artist_ids);
  if (!artist_songs.isEmpty()) {
    DeleteSongs(artist_songs);
  }

}

void CollectionBackend::MarkSongsUnavailable(const SongList &songs, const bool unavailable) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  // Songs are expired by when they were last seen, which is only updated for available songs after a scan.
  // A song which becomes unavailable is last seen now, otherwise the scan which marks it unavailable expires it right away when the previous scan was long ago, for example when Strawberry wasn't started for a long time and the drive with the music isn't mounted yet.
  // A song which was already unavailable keeps when it was last seen.
  // Only the songs which still have the URL the scan found are changed, a song which was moved to another collection directory can be found by the scan of the directory it was in before the song was updated with the new URL by the scan of the other directory.
  SqlQuery query(db);
  if (unavailable) {
    query.prepare(QStringLiteral("UPDATE %1 SET lastseen = CASE WHEN unavailable = 0 THEN :lastseen ELSE lastseen END, unavailable = 1 WHERE ROWID = :id AND url IN (:url1, :url2, :url3, :url4)").arg(songs_table_));
  }
  else {
    query.prepare(QStringLiteral("UPDATE %1 SET unavailable = 0 WHERE ROWID = :id AND url IN (:url1, :url2, :url3, :url4)").arg(songs_table_));
  }

  const qint64 lastseen = QDateTime::currentSecsSinceEpoch();
  SongList changed_songs;
  ScopedSqlTransaction transaction(&db);
  if (!transaction.started()) return;
  for (const Song &song : songs) {
    query.BindValue(u":id"_s, song.id());
    query.BindValue(u":url1"_s, song.url().toString());
    query.BindValue(u":url2"_s, song.url().toString(QUrl::FullyEncoded));
    query.BindValue(u":url3"_s, song.url().toEncoded(QUrl::FullyDecoded));
    query.BindValue(u":url4"_s, song.url().toEncoded(QUrl::FullyEncoded));
    if (unavailable) {
      query.BindValue(u":lastseen"_s, lastseen);
    }
    if (!query.Exec()) {
      db_->ReportErrors(query);
      return;
    }
    if (query.numRowsAffected() > 0) {
      if (unavailable) {
        changed_songs << song;
      }
      else {
        // The song was read when the scan started, it can have been changed since, for example the play count, so the receivers should get it as it is now.
        const Song available_song = GetSongById(song.id(), db);
        if (!available_song.is_valid()) return;
        changed_songs << available_song;
      }
    }
  }
  if (!transaction.Commit()) return;

  if (changed_songs.isEmpty()) return;

  if (unavailable) {
    Q_EMIT SongsDeleted(changed_songs);
  }
  else {
    Q_EMIT SongsAdded(changed_songs);
  }

  UpdateTotalSongCountAsync();
  UpdateTotalArtistCountAsync();
  UpdateTotalAlbumCountAsync();

}

QStringList CollectionBackend::GetAll(const QString &column) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  CollectionQuery query(db, songs_table_);
  query.SetColumnSpec(u"DISTINCT "_s + column);
  query.AddCompilationRequirement(false);

  if (!query.Exec()) {
    ReportErrors(query);
    return QStringList();
  }

  QStringList ret;
  while (query.Next()) {
    ret << query.Value(0).toString();
  }
  return ret;

}

QStringList CollectionBackend::GetAllArtists() {

  return GetAll(u"artist"_s);

}

QStringList CollectionBackend::GetAllArtistsWithAlbums() {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  // Albums with 'albumartist' field set:
  CollectionQuery query(db, songs_table_);
  query.SetColumnSpec(u"DISTINCT albumartist"_s);
  query.AddCompilationRequirement(false);
  query.AddWhere(u"album"_s, ""_L1, u"!="_s);

  // Albums with no 'albumartist' (extract 'artist'):
  CollectionQuery query2(db, songs_table_);
  query2.SetColumnSpec(u"DISTINCT artist"_s);
  query2.AddCompilationRequirement(false);
  query2.AddWhere(u"album"_s, ""_L1, u"!="_s);
  query2.AddWhere(u"albumartist"_s, ""_L1, u"="_s);

  if (!query.Exec()) {
    ReportErrors(query);
    return QStringList();
  }
  if (!query2.Exec()) {
    ReportErrors(query2);
    return QStringList();
  }

  QSet<QString> artists;
  while (query.Next()) {
    artists << query.Value(0).toString();
  }

  while (query2.Next()) {
    artists << query2.Value(0).toString();
  }

  return QStringList(artists.values());

}

CollectionBackend::AlbumList CollectionBackend::GetAllAlbums() {
  return GetAlbums(QString(), false);
}

CollectionBackend::AlbumList CollectionBackend::GetAlbumsByArtist(const QString &artist) {
  return GetAlbums(artist, false);
}

SongList CollectionBackend::GetArtistSongs(const QString &effective_albumartist) {

  QSqlDatabase db(db_->Connect());
  QMutexLocker l(db_->Mutex());

  CollectionQuery query(db, songs_table_);
  query.AddCompilationRequirement(false);
  query.AddWhere(u"effective_albumartist"_s, effective_albumartist);

  SongList songs;
  if (!ExecCollectionQuery(&query, songs)) {
    ReportErrors(query);
  }

  return songs;

}

SongList CollectionBackend::GetAlbumSongs(const QString &effective_albumartist, const QString &album) {

  QSqlDatabase db(db_->Connect());
  QMutexLocker l(db_->Mutex());

  // The album is matched like when the album art is updated, the songs of compilations are included, but the songs of all discs.
  CollectionQuery query(db, songs_table_);
  query.AddAlbumRequirement(effective_albumartist, album);

  SongList songs;
  if (!ExecCollectionQuery(&query, songs)) {
    ReportErrors(query);
  }

  return songs;

}

// The songs of the album with the disc number, or without a disc number, matched like when the album art is updated.
SongList CollectionBackend::GetAlbumDiscSongs(const QString &effective_albumartist, const QString &album, const int disc) {

  QSqlDatabase db(db_->Connect());
  QMutexLocker l(db_->Mutex());

  CollectionQuery query(db, songs_table_);
  query.AddAlbumRequirement(effective_albumartist, album);
  query.AddDiscRequirement(disc);

  SongList songs;
  if (!ExecCollectionQuery(&query, songs)) {
    ReportErrors(query);
  }

  return songs;

}

SongList CollectionBackend::GetSongsByAlbum(const QString &album) {

  QSqlDatabase db(db_->Connect());
  QMutexLocker l(db_->Mutex());

  CollectionQuery query(db, songs_table_);
  query.AddCompilationRequirement(false);
  query.AddWhere(u"album"_s, album);

  SongList songs;
  if (!ExecCollectionQuery(&query, songs)) {
    ReportErrors(query);
  }

  return songs;

}

bool CollectionBackend::ExecCollectionQuery(CollectionQuery *query, SongList &songs) {

  query->SetColumnSpec(u"%songs_table.ROWID, "_s + Song::kColumnSpec);

  if (!query->Exec()) return false;

  while (query->Next()) {
    Song song(source_);
    song.InitFromQuery(*query, true);
    songs << song;
  }
  return true;

}

bool CollectionBackend::ExecCollectionQuery(CollectionQuery *query, SongMap &songs) {

  query->SetColumnSpec(u"%songs_table.ROWID, "_s + Song::kColumnSpec);

  if (!query->Exec()) return false;

  while (query->Next()) {
    Song song(source_);
    song.InitFromQuery(*query, true);
    songs.insert(song.song_id(), song);
  }
  return true;

}

Song CollectionBackend::GetSongById(const int id) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());
  return GetSongById(id, db);

}

SongList CollectionBackend::GetSongsById(const QList<int> &ids) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  QStringList str_ids;
  str_ids.reserve(ids.count());
  for (const int id : ids) {
    str_ids << QString::number(id);
  }

  return GetSongsById(str_ids, db);

}

SongList CollectionBackend::GetSongsById(const QStringList &ids) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  return GetSongsById(ids, db);

}

Song CollectionBackend::GetSongById(const int id, QSqlDatabase &db) {

  SongList list = GetSongsById(QStringList() << QString::number(id), db);
  if (list.isEmpty()) return Song();
  return list.first();

}

SongList CollectionBackend::GetSongsById(const QStringList &ids, QSqlDatabase &db) {

  QString in = ids.join(u',');

  SqlQuery q(db);
  q.prepare(QStringLiteral("SELECT %1 FROM %2 WHERE ROWID IN (%3)").arg(Song::kRowIdColumnSpec, songs_table_, in));
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return SongList();
  }

  SongList ret;
  while (q.next()) {
    Song song(source_);
    song.InitFromQuery(q, true);
    ret << song;
  }
  return ret;

}

Song CollectionBackend::GetSongByUrl(const QUrl &url, const qint64 beginning) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  SqlQuery q(db);
  q.prepare(QStringLiteral("SELECT %1 FROM %2 WHERE (url = :url1 OR url = :url2 OR url = :url3 OR url = :url4) AND beginning = :beginning AND unavailable = 0").arg(Song::kRowIdColumnSpec, songs_table_));
  q.BindValue(u":url1"_s, url.toString());
  q.BindValue(u":url2"_s, url.toString(QUrl::FullyEncoded));
  q.BindValue(u":url3"_s, url.toEncoded(QUrl::FullyDecoded));
  q.BindValue(u":url4"_s, url.toEncoded(QUrl::FullyEncoded));
  q.BindValue(u":beginning"_s, beginning);

  if (!q.Exec()) {
    db_->ReportErrors(q);
    return Song();
  }

  if (!q.next()) {
    return Song();
  }

  Song song(source_);
  song.InitFromQuery(q, true);

  return song;

}

Song CollectionBackend::GetSongByUrlAndTrack(const QUrl &url, const int track) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  SqlQuery q(db);
  q.prepare(QStringLiteral("SELECT %1 FROM %2 WHERE (url = :url1 OR url = :url2 OR url = :url3 OR url = :url4) AND track = :track AND unavailable = 0").arg(Song::kRowIdColumnSpec, songs_table_));
  q.BindValue(u":url1"_s, url.toString());
  q.BindValue(u":url2"_s, url.toString(QUrl::FullyEncoded));
  q.BindValue(u":url3"_s, url.toEncoded(QUrl::FullyDecoded));
  q.BindValue(u":url4"_s, url.toEncoded(QUrl::FullyEncoded));
  q.BindValue(u":track"_s, track);

  if (!q.Exec()) {
    db_->ReportErrors(q);
    return Song();
  }

  if (!q.next()) {
    return Song();
  }

  Song song(source_);
  song.InitFromQuery(q, true);

  return song;

}

SongList CollectionBackend::GetSongsByUrl(const QUrl &url, const bool unavailable) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  SqlQuery q(db);
  // In the order of the songs in the file, like the tracks of a CUE sheet.
  q.prepare(QStringLiteral("SELECT %1 FROM %2 WHERE (url = :url1 OR url = :url2 OR url = :url3 OR url = :url4) AND unavailable = :unavailable ORDER BY beginning").arg(Song::kRowIdColumnSpec, songs_table_));
  q.BindValue(u":url1"_s, url.toString());
  q.BindValue(u":url2"_s, url.toString(QUrl::FullyEncoded));
  q.BindValue(u":url3"_s, url.toEncoded(QUrl::FullyDecoded));
  q.BindValue(u":url4"_s, url.toEncoded(QUrl::FullyEncoded));
  q.BindValue(u":unavailable"_s, (unavailable ? 1 : 0));

  SongList songs;
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return SongList();
  }
  while (q.next()) {
    Song song(source_);
    song.InitFromQuery(q, true);
    songs << song;
  }

  return songs;

}


Song CollectionBackend::GetSongBySongId(const QString &song_id) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());
  return GetSongBySongId(song_id, db);

}

SongList CollectionBackend::GetSongsBySongId(const QStringList &song_ids) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  return GetSongsBySongId(song_ids, db);

}

SongList CollectionBackend::GetSongsByColumnValues(const QString &column, const QStringList &values) {

  if (values.isEmpty()) return SongList();

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  // Bind each value as a positional parameter so the values can't break out of the SQL, the column is only one of the callers' fixed column names.
  QStringList placeholders;
  placeholders.reserve(values.count());
  for (qsizetype i = 0; i < values.count(); ++i) {
    placeholders << u"?"_s;
  }

  SqlQuery q(db);
  q.prepare(QStringLiteral("SELECT %1 FROM %2 WHERE %3 IN (%4)").arg(Song::kRowIdColumnSpec, songs_table_, column, placeholders.join(u',')));
  for (const QString &value : values) {
    q.addBindValue(value);
  }
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return SongList();
  }

  SongList ret;
  while (q.next()) {
    Song song(source_);
    song.InitFromQuery(q, true);
    ret << song;
  }

  return ret;

}

Song CollectionBackend::GetSongBySongId(const QString &song_id, QSqlDatabase &db) {

  SongList list = GetSongsBySongId(QStringList() << song_id, db);
  if (list.isEmpty()) return Song();
  return list.first();

}

SongList CollectionBackend::GetSongsBySongId(const QStringList &song_ids, QSqlDatabase &db) {

  // Bind each id as a positional parameter so the (possibly untrusted) song ids can't break out of the SQL.
  QStringList placeholders;
  placeholders.reserve(song_ids.count());
  for (int i = 0; i < song_ids.count(); ++i) {
    placeholders << u"?"_s;
  }
  const QString in = placeholders.join(u',');

  SqlQuery q(db);
  q.prepare(QStringLiteral("SELECT %1 FROM %2 WHERE SONG_ID IN (%3)").arg(Song::kRowIdColumnSpec, songs_table_, in));
  for (const QString &song_id : song_ids) {
    q.addBindValue(song_id);
  }
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return SongList();
  }

  SongList ret;
  while (q.next()) {
    Song song(source_);
    song.InitFromQuery(q, true);
    ret << song;
  }

  return ret;

}

SongList CollectionBackend::GetSongsByFingerprint(const QString &fingerprint) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  SqlQuery q(db);
  q.prepare(QStringLiteral("SELECT %1 FROM %2 WHERE fingerprint = :fingerprint").arg(Song::kRowIdColumnSpec, songs_table_));
  q.BindValue(u":fingerprint"_s, fingerprint);
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return SongList();
  }

  SongList songs;
  while (q.next()) {
    Song song(source_);
    song.InitFromQuery(q, true);
    songs << song;
  }

  return songs;

}


CollectionBackend::AlbumList CollectionBackend::GetCompilationAlbums() {
  return GetAlbums(QString(), true);
}

SongList CollectionBackend::GetCompilationSongs(const QString &album) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  CollectionQuery query(db, songs_table_);
  query.SetColumnSpec(u"%songs_table.ROWID, "_s + Song::kColumnSpec);
  query.AddCompilationRequirement(true);
  query.AddWhere(u"album"_s, album);

  if (!query.Exec()) {
    ReportErrors(query);
    return SongList();
  }

  SongList ret;
  while (query.Next()) {
    Song song(source_);
    song.InitFromQuery(query, true);
    ret << song;
  }
  return ret;

}

void CollectionBackend::CompilationsNeedUpdating() {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  // Look for albums that have songs by more than one 'effective album artist' in the same directory

  SqlQuery q(db);
  q.prepare(QStringLiteral("SELECT effective_albumartist, album, url, compilation_detected FROM %1 WHERE unavailable = 0 ORDER BY album").arg(songs_table_));
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return;
  }

  // By the directory and the album.
  QMap<std::pair<QString, QString>, CompilationInfo> compilation_info;
  while (q.next()) {
    QString artist = q.value(0).toString();
    QString album = q.value(1).toString();
    QUrl url = QUrl::fromEncoded(q.value(2).toString().toUtf8());
    bool compilation_detected = q.value(3).toBool();

    // Ignore songs that don't have an album field set
    if (album.isEmpty()) continue;

    // Find the directory the song is in
    QString directory = url.toString(QUrl::PreferLocalFile | QUrl::RemoveFilename);

    CompilationInfo &info = compilation_info[std::make_pair(directory, album)];
    QList<QUrl> &urls = compilation_detected ? info.urls_compilation_detected : info.urls_not_compilation_detected;
    if (!urls.contains(url)) {
      urls << url;
    }
    if (!info.artists.contains(artist)) {
      info.artists << artist;
    }
  }

  // Now mark the songs that we think are in compilations
  SongList changed_songs;

  ScopedSqlTransaction transaction(&db);
  if (!transaction.started()) return;

  QMap<std::pair<QString, QString>, CompilationInfo>::const_iterator it = compilation_info.constBegin();
  for (; it != compilation_info.constEnd(); ++it) {
    const CompilationInfo &info = it.value();

    // If there were more than one 'effective album artist' for this album directory, then it's a compilation.
    // Only update the URLs with songs that are not marked correctly already, the others don't change.
    const bool compilation_detected = info.artists.count() > 1;
    const QList<QUrl> &urls = compilation_detected ? info.urls_not_compilation_detected : info.urls_compilation_detected;
    for (const QUrl &url : urls) {
      if (!UpdateCompilations(db, changed_songs, url, compilation_detected) && !transaction.active()) return;
    }
  }

  if (!transaction.Commit()) return;

  if (!changed_songs.isEmpty()) {
    Q_EMIT SongsChanged(changed_songs);
  }

}

bool CollectionBackend::UpdateCompilations(const QSqlDatabase &db, SongList &changed_songs, const QUrl &url, const bool compilation_detected) {

  SongList songs;
  {  // Get song, so we can tell the model its updated
    SqlQuery q(db);
    q.prepare(QStringLiteral("SELECT %1 FROM %2 WHERE (url = :url1 OR url = :url2 OR url = :url3 OR url = :url4) AND unavailable = 0").arg(Song::kRowIdColumnSpec, songs_table_));
    q.BindValue(u":url1"_s, url.toString());
    q.BindValue(u":url2"_s, url.toString(QUrl::FullyEncoded));
    q.BindValue(u":url3"_s, url.toEncoded(QUrl::FullyDecoded));
    q.BindValue(u":url4"_s, url.toEncoded(QUrl::FullyEncoded));
    if (q.Exec()) {
      while (q.next()) {
        Song song(source_);
        song.InitFromQuery(q, true);
        song.set_compilation_detected(compilation_detected);
        songs << song;
      }
    }
    else {
      db_->ReportErrors(q);
      return false;
    }
  }

  // Update the song
  SqlQuery q(db);
  q.prepare(QStringLiteral("UPDATE %1 SET compilation_detected = :compilation_detected, compilation_effective = ((compilation OR :compilation_detected OR compilation_on) AND NOT compilation_off) + 0 WHERE (url = :url1 OR url = :url2 OR url = :url3 OR url = :url4) AND unavailable = 0").arg(songs_table_));
  q.BindValue(u":compilation_detected"_s, static_cast<int>(compilation_detected));
  q.BindValue(u":url1"_s, url.toString());
  q.BindValue(u":url2"_s, url.toString(QUrl::FullyEncoded));
  q.BindValue(u":url3"_s, url.toEncoded(QUrl::FullyDecoded));
  q.BindValue(u":url4"_s, url.toEncoded(QUrl::FullyEncoded));
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return false;
  }

  changed_songs << songs;

  return true;

}

// The cover of each album is the cover of its first song, a cover in the cache is also used when it's not in the database, like for the songs, otherwise the album is listed without a cover, and fetching the missing covers replaces the cover in the cache.
CollectionBackend::AlbumList CollectionBackend::GetAlbums(const QString &artist, const bool compilation_required) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  CollectionQuery query(db, songs_table_);
  query.SetColumnSpec(u"url, filetype, cue_path, effective_albumartist, album, compilation_effective, art_embedded, art_automatic, art_manual, art_unset, disc, artist, albumartist"_s);
  query.SetOrderBy(u"effective_albumartist, album, url"_s);

  if (compilation_required) {
    query.AddCompilationRequirement(true);
  }
  else if (!artist.isEmpty()) {
    query.AddCompilationRequirement(false);
    query.AddWhere(u"effective_albumartist"_s, artist);
  }

  if (!query.Exec()) {
    ReportErrors(query);
    return AlbumList();
  }

  // The parts of the key are kept separate, joined with a dash "A-B" and "C" would have the same key as "A" and "B-C", and an album without an album artist the same key as the songs without an album of an artist with that name.
  QMap<QStringList, Album> albums;
  while (query.Next()) {

    Album album_info;
    QUrl url = QUrl::fromEncoded(query.Value(0).toByteArray());

    album_info.filetype = static_cast<Song::FileType>(query.Value(1).toInt());
    const QString filetype = Song::TextForFiletype(album_info.filetype);
    album_info.cue_path = query.Value(2).toString();

    album_info.compilation = query.Value(5).toBool();
    if (!album_info.compilation) {
      album_info.album_artist = query.Value(3).toString();
    }

    album_info.album = query.Value(4).toString();

    album_info.art_embedded = query.Value(6).toBool();

    const QString art_automatic = query.Value(7).toString();
    static const QRegularExpression regex_url_schema(u"..+:.*"_s);
    if (art_automatic.contains(regex_url_schema)) {
      album_info.art_automatic = QUrl::fromEncoded(art_automatic.toUtf8());
    }
    else {
      album_info.art_automatic = QUrl::fromLocalFile(art_automatic);
    }

    const QString art_manual = query.Value(8).toString();
    if (art_manual.contains(regex_url_schema)) {
      album_info.art_manual = QUrl::fromEncoded(art_manual.toUtf8());
    }
    else {
      album_info.art_manual = QUrl::fromLocalFile(art_manual);
    }

    album_info.art_unset = query.Value(9).toBool();
    album_info.disc = query.Value(10).toInt();

    // Songs from CUE sheets are listed as a separate album, the cover can't be embedded in them like for the songs in their own files, and the album only has the CUE sheet of its first song.
    // The discs of an album are listed separately, since each disc has its own cover, the disc number is padded, so the discs are sorted by number.
    const QString disc = QString::number(std::max(0, album_info.disc)).rightJustified(10, u'0');
    const QStringList key = QStringList() << album_info.album_artist << album_info.album << disc << filetype << (album_info.cue_path.isEmpty() ? QString() : u"cue"_s);

    if (albums.contains(key)) {
      albums[key].urls.append(url);
    }
    else {
      album_info.urls << url;
      Song song(source_);
      song.set_artist(query.Value(11).toString());
      song.set_albumartist(query.Value(12).toString());
      song.set_album(album_info.album);
      song.set_disc(album_info.disc);
      song.set_compilation(album_info.compilation);
      song.set_art_embedded(album_info.art_embedded);
      song.set_art_manual(album_info.art_manual);
      song.InitArtManual();
      album_info.art_manual = song.art_manual();
      album_info.cover_albumartist = song.cover_albumartist();
      albums.insert(key, album_info);
    }

  }

  return albums.values();

}

QString CollectionBackend::AlbumWhereClause(const QString &effective_albumartist, const int disc) {

  // Albums without an album artist are compilations or albums without an artist, they are listed like that by GetAlbums(), so the cover manager updates them without an album artist.
  if (effective_albumartist.isEmpty()) {
    return QLatin1String(CollectionQuery::kNoAlbumArtistWhereClause) + " AND album = :album AND "_L1 + CollectionQuery::DiscWhereClause(disc);
  }

  return "effective_albumartist = :effective_albumartist AND "_L1 + QLatin1String(CollectionQuery::kNotCompilationWhereClause) + " AND album = :album AND "_L1 + CollectionQuery::DiscWhereClause(disc);

}

SongList CollectionBackend::GetAlbumSongsForArtUpdate(const QSqlDatabase &db, const QString &effective_albumartist, const QString &album, const int disc) {

  SongList songs;

  CollectionQuery q(db, songs_table_);
  q.SetColumnSpec(Song::kRowIdColumnSpec);
  q.AddAlbumRequirement(effective_albumartist, album);
  q.AddDiscRequirement(disc);
  if (!q.Exec()) {
    ReportErrors(q);
    return songs;
  }
  while (q.Next()) {
    Song song(source_);
    song.InitFromQuery(q, true);
    songs << song;
  }

  return songs;

}

void CollectionBackend::UpdateEmbeddedAlbumArtAsync(const QString &effective_albumartist, const QString &album, const int disc, const bool art_embedded) {

  QMetaObject::invokeMethod(this, "UpdateEmbeddedAlbumArt", Qt::QueuedConnection, Q_ARG(QString, effective_albumartist), Q_ARG(QString, album), Q_ARG(int, disc), Q_ARG(bool, art_embedded));

}

void CollectionBackend::UpdateEmbeddedAlbumArt(const QString &effective_albumartist, const QString &album, const int disc, const bool art_embedded) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  {
    SqlQuery q(db);
    // Removing the embedded cover keeps art_unset, since deleting and unsetting a cover removes the embedded cover after the cover is unset.
    // A new embedded cover replaces the manual cover, which would otherwise still be shown.
    if (art_embedded) {
      q.prepare(QStringLiteral("UPDATE %1 SET art_embedded = :art_embedded, art_manual = '', art_unset = 0 WHERE %2 AND unavailable = 0").arg(songs_table_, AlbumWhereClause(effective_albumartist, disc)));
    }
    else {
      q.prepare(QStringLiteral("UPDATE %1 SET art_embedded = :art_embedded WHERE %2 AND unavailable = 0").arg(songs_table_, AlbumWhereClause(effective_albumartist, disc)));
    }
    q.BindValue(u":art_embedded"_s, art_embedded ? 1 : 0);
    if (!effective_albumartist.isEmpty()) q.BindValue(u":effective_albumartist"_s, effective_albumartist);
    q.BindStringValue(u":album"_s, album);
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
  }

  const SongList songs = GetAlbumSongsForArtUpdate(db, effective_albumartist, album, disc);
  if (!songs.isEmpty()) {
    Q_EMIT AlbumArtChanged(songs);
    Q_EMIT SongsChanged(songs);
  }

}

void CollectionBackend::UpdateEmbeddedAlbumArtByUrlsAsync(const QList<QUrl> &urls, const bool art_embedded) {

  QMetaObject::invokeMethod(this, [this, urls, art_embedded]() { UpdateEmbeddedAlbumArtByUrls(urls, art_embedded); }, Qt::QueuedConnection);

}

void CollectionBackend::UpdateEmbeddedAlbumArtByUrls(const QList<QUrl> &urls, const bool art_embedded) {

  // The songs are read and updated while holding the lock, so the songs sent with SongsChanged are not changed by another thread in between.
  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  // Only the songs in the files the cover was saved to are updated, the album can have songs in other files, like copies of the album in another file type.
  // Each URL is only used once, the songs of a CUE sheet share the URL of the file, and GetSongsByUrl() already returns all of them.
  SongList songs;
  QList<QUrl> unique_urls;
  for (const QUrl &url : urls) {
    if (unique_urls.contains(url)) continue;
    unique_urls << url;
    songs << GetSongsByUrl(url);
  }
  if (songs.isEmpty()) return;

  {
    SqlQuery q(db);
    // Removing the embedded cover keeps art_unset, and a new embedded cover replaces the manual cover, like in UpdateEmbeddedAlbumArt().
    if (art_embedded) {
      q.prepare(QStringLiteral("UPDATE %1 SET art_embedded = 1, art_manual = '', art_unset = 0 WHERE ROWID = :id").arg(songs_table_));
    }
    else {
      q.prepare(QStringLiteral("UPDATE %1 SET art_embedded = 0 WHERE ROWID = :id").arg(songs_table_));
    }

    ScopedSqlTransaction transaction(&db);
    if (!transaction.started()) return;
    for (const Song &song : std::as_const(songs)) {
      q.BindValue(u":id"_s, song.id());
      if (!q.Exec()) {
        db_->ReportErrors(q);
        return;
      }
    }
    // The updates are rolled back when committing fails, the songs are not changed then.
    if (!transaction.Commit()) return;
  }

  for (Song &song : songs) {
    song.set_art_embedded(art_embedded);
    if (art_embedded) {
      song.clear_art_manual();
      song.set_art_unset(false);
    }
  }

  Q_EMIT AlbumArtChanged(songs);
  Q_EMIT SongsChanged(songs);

}

void CollectionBackend::UpdateManualAlbumArtAsync(const QString &effective_albumartist, const QString &album, const int disc, const QUrl &art_manual) {

  QMetaObject::invokeMethod(this, "UpdateManualAlbumArt", Qt::QueuedConnection, Q_ARG(QString, effective_albumartist), Q_ARG(QString, album), Q_ARG(int, disc), Q_ARG(QUrl, art_manual));

}

void CollectionBackend::UpdateManualAlbumArt(const QString &effective_albumartist, const QString &album, const int disc, const QUrl &art_manual) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  {
    SqlQuery q(db);
    q.prepare(QStringLiteral("UPDATE %1 SET art_manual = :art_manual, art_unset = 0 WHERE %2 AND unavailable = 0").arg(songs_table_, AlbumWhereClause(effective_albumartist, disc)));
    q.BindValue(u":art_manual"_s, art_manual.isValid() ? art_manual.toString(QUrl::FullyEncoded) : ""_L1);
    if (!effective_albumartist.isEmpty()) q.BindValue(u":effective_albumartist"_s, effective_albumartist);
    q.BindStringValue(u":album"_s, album);
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
  }

  const SongList songs = GetAlbumSongsForArtUpdate(db, effective_albumartist, album, disc);
  if (!songs.isEmpty()) {
    Q_EMIT AlbumArtChanged(songs);
    Q_EMIT SongsChanged(songs);
  }

}

void CollectionBackend::UpdateManualSongArtAsync(const QUrl &url, const qint64 beginning, const QUrl &art_manual) {

  QMetaObject::invokeMethod(this, [this, url, beginning, art_manual]() { UpdateManualSongArt(url, beginning, art_manual); }, Qt::QueuedConnection);

}

// Only updates the song, for songs without an album, which would otherwise all be updated as one album.
void CollectionBackend::UpdateManualSongArt(const QUrl &url, const qint64 beginning, const QUrl &art_manual) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  Song song = GetSongByUrl(url, beginning);
  if (!song.is_valid()) return;

  {
    SqlQuery q(db);
    q.prepare(QStringLiteral("UPDATE %1 SET art_manual = :art_manual, art_unset = 0 WHERE ROWID = :id").arg(songs_table_));
    q.BindValue(u":art_manual"_s, art_manual.isValid() ? art_manual.toString(QUrl::FullyEncoded) : ""_L1);
    q.BindValue(u":id"_s, song.id());
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
  }

  song.set_art_manual(art_manual);
  song.set_art_unset(false);

  Q_EMIT AlbumArtChanged(SongList() << song);
  Q_EMIT SongsChanged(SongList() << song);

}

void CollectionBackend::UnsetAlbumArtAsync(const QString &effective_albumartist, const QString &album, const int disc) {

  QMetaObject::invokeMethod(this, "UnsetAlbumArt", Qt::QueuedConnection, Q_ARG(QString, effective_albumartist), Q_ARG(QString, album), Q_ARG(int, disc));

}

void CollectionBackend::UnsetAlbumArt(const QString &effective_albumartist, const QString &album, const int disc) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  {
    SqlQuery q(db);
    q.prepare(QStringLiteral("UPDATE %1 SET art_unset = 1, art_manual = '', art_automatic = '', art_embedded = 0 WHERE %2 AND unavailable = 0").arg(songs_table_, AlbumWhereClause(effective_albumartist, disc)));
    if (!effective_albumartist.isEmpty()) q.BindValue(u":effective_albumartist"_s, effective_albumartist);
    q.BindStringValue(u":album"_s, album);
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
  }

  const SongList songs = GetAlbumSongsForArtUpdate(db, effective_albumartist, album, disc);
  if (!songs.isEmpty()) {
    Q_EMIT SongsChanged(songs);
  }

}

void CollectionBackend::ClearAlbumArtAsync(const QString &effective_albumartist, const QString &album, const int disc, const bool unset) {

  QMetaObject::invokeMethod(this, "ClearAlbumArt", Qt::QueuedConnection, Q_ARG(QString, effective_albumartist), Q_ARG(QString, album), Q_ARG(int, disc), Q_ARG(bool, unset));

}

void CollectionBackend::ClearAlbumArt(const QString &effective_albumartist, const QString &album, const int disc, const bool art_unset) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  {
    SqlQuery q(db);
    q.prepare(QStringLiteral("UPDATE %1 SET art_embedded = 0, art_automatic = '', art_manual = '', art_unset = :art_unset WHERE %2 AND unavailable = 0").arg(songs_table_, AlbumWhereClause(effective_albumartist, disc)));
    q.BindValue(u":art_unset"_s, art_unset ? 1 : 0);
    if (!effective_albumartist.isEmpty()) q.BindValue(u":effective_albumartist"_s, effective_albumartist);
    q.BindStringValue(u":album"_s, album);
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
  }

  const SongList songs = GetAlbumSongsForArtUpdate(db, effective_albumartist, album, disc);
  if (!songs.isEmpty()) {
    Q_EMIT SongsChanged(songs);
  }

}

void CollectionBackend::ClearDeletedAlbumArtAsync(const QString &effective_albumartist, const QString &album, const int disc, const QList<QUrl> &urls, const QList<QUrl> &art_urls) {

  QMetaObject::invokeMethod(this, [this, effective_albumartist, album, disc, urls, art_urls]() { ClearDeletedAlbumArt(effective_albumartist, album, disc, urls, art_urls); }, Qt::QueuedConnection);

}

// Clears the art of the songs in the files the cover was deleted for, and the deleted cover files of the other songs of the album, like copies of the album in another file type, which keep their embedded cover.
void CollectionBackend::ClearDeletedAlbumArt(const QString &effective_albumartist, const QString &album, const int disc, const QList<QUrl> &urls, const QList<QUrl> &art_urls) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  SongList songs;
  const SongList album_songs = GetAlbumSongsForArtUpdate(db, effective_albumartist, album, disc);
  for (Song song : album_songs) {
    if (ClearDeletedArt(song, urls, art_urls)) songs << song;
  }
  if (songs.isEmpty()) return;

  {
    SqlQuery q(db);
    q.prepare(QStringLiteral("UPDATE %1 SET art_embedded = :art_embedded, art_automatic = :art_automatic, art_manual = :art_manual, art_unset = :art_unset WHERE ROWID = :id").arg(songs_table_));

    ScopedSqlTransaction transaction(&db);
    if (!transaction.started()) return;
    for (const Song &song : std::as_const(songs)) {
      q.BindBoolValue(u":art_embedded"_s, song.art_embedded());
      q.BindUrlValue(u":art_automatic"_s, song.art_automatic());
      q.BindUrlValue(u":art_manual"_s, song.art_manual());
      q.BindBoolValue(u":art_unset"_s, song.art_unset());
      q.BindValue(u":id"_s, song.id());
      if (!q.Exec()) {
        db_->ReportErrors(q);
        return;
      }
    }
    if (!transaction.Commit()) return;
  }

  Q_EMIT SongsChanged(songs);

}

// Returns false when nothing of the art of the song was deleted.
bool CollectionBackend::ClearDeletedArt(Song &song, const QList<QUrl> &urls, const QList<QUrl> &art_urls) {

  const bool clear_all = urls.contains(song.url());
  const bool clear_art_automatic = !song.art_automatic().isEmpty() && (clear_all || art_urls.contains(song.art_automatic()));
  const bool clear_art_manual = !song.art_manual().isEmpty() && (clear_all || art_urls.contains(song.art_manual()));
  if (!clear_art_automatic && !clear_art_manual && !(clear_all && (song.art_embedded() || song.art_unset()))) return false;

  if (clear_art_automatic) song.clear_art_automatic();
  if (clear_art_manual) song.clear_art_manual();
  if (clear_all) {
    song.set_art_embedded(false);
    song.set_art_unset(false);
  }

  return true;

}

void CollectionBackend::ForceCompilation(const QString &album, const QStringList &artists, const QStringList &directories, const bool on) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  // Only the songs in the directories are changed, an album with the same name in another directory is another album, like when compilations are detected.
  QStringList song_ids;
  for (const QString &artist : artists) {
    // The songs without an artist are only the songs of the album without an artist, not the songs of all artists, an empty artist is stored as an empty string.
    SqlQuery q(db);
    q.prepare(QStringLiteral("SELECT %1 FROM %2 WHERE album = :album AND artist = :artist AND unavailable = 0").arg(Song::kRowIdColumnSpec, songs_table_));
    q.BindStringValue(u":album"_s, album);
    q.BindStringValue(u":artist"_s, artist);
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
    while (q.next()) {
      Song song(source_);
      song.InitFromQuery(q, true);
      if (directories.contains(song.url().toString(QUrl::PreferLocalFile | QUrl::RemoveFilename))) {
        song_ids << QString::number(song.id());
      }
    }
  }

  if (song_ids.isEmpty()) return;

  ScopedSqlTransaction transaction(&db);
  if (!transaction.started()) return;
  for (const QString &song_id : std::as_const(song_ids)) {
    SqlQuery q(db);
    q.prepare(QStringLiteral("UPDATE %1 SET compilation_on = :compilation_on, compilation_off = :compilation_off, compilation_effective = ((compilation OR compilation_detected OR :compilation_on) AND NOT :compilation_off) + 0 WHERE ROWID = :id").arg(songs_table_));
    q.BindValue(u":compilation_on"_s, on ? 1 : 0);
    q.BindValue(u":compilation_off"_s, on ? 0 : 1);
    q.BindValue(u":id"_s, song_id.toInt());
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
  }
  if (!transaction.Commit()) return;

  const SongList songs = GetSongsById(song_ids, db);
  if (!songs.isEmpty()) {
    Q_EMIT SongsChanged(songs);
  }

}

void CollectionBackend::IncrementPlayCount(const int id) {

  if (id == -1) return;

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  SqlQuery q(db);
  q.prepare(QStringLiteral("UPDATE %1 SET playcount = playcount + 1, lastplayed = :now WHERE ROWID = :id").arg(songs_table_));
  q.BindValue(u":now"_s, QDateTime::currentSecsSinceEpoch());
  q.BindValue(u":id"_s, id);
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return;
  }

  // The song was deleted from the collection, for example while it was playing.
  const Song new_song = GetSongById(id, db);
  if (!new_song.is_valid()) return;

  Q_EMIT SongsStatisticsChanged(SongList() << new_song);

}

void CollectionBackend::IncrementSkipCount(const int id, const float progress) {

  Q_UNUSED(progress);

  if (id == -1) return;

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  SqlQuery q(db);
  q.prepare(QStringLiteral("UPDATE %1 SET skipcount = skipcount + 1 WHERE ROWID = :id").arg(songs_table_));
  q.BindValue(u":id"_s, id);
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return;
  }

  // The song was deleted from the collection, for example while it was playing.
  const Song new_song = GetSongById(id, db);
  if (!new_song.is_valid()) return;

  Q_EMIT SongsStatisticsChanged(SongList() << new_song);

}

void CollectionBackend::ResetPlayStatistics(const int id, const bool save_tags) {

  if (id == -1) return;

  ResetPlayStatistics(QList<int>() << id, save_tags);

}

void CollectionBackend::ResetPlayStatistics(const QList<int> &id_list, const bool save_tags) {

  if (id_list.isEmpty()) return;

  QStringList id_str_list;
  id_str_list.reserve(id_list.count());
  for (const int id : id_list) {
    id_str_list << QString::number(id);
  }

  const bool success = ResetPlayStatistics(id_str_list);
  if (success) {
    const SongList songs = GetSongsById(id_list);
    Q_EMIT SongsStatisticsChanged(songs, save_tags);
  }

}

bool CollectionBackend::ResetPlayStatistics(const QStringList &id_str_list) {

  if (id_str_list.isEmpty()) return false;

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  // The IDs are integers (QString::number of a QList<int>), so they can be inlined safely.
  // A bound ":ids" parameter would be treated as a single scalar string ("1,2,3") and match no rows.
  SqlQuery q(db);
  q.prepare(QStringLiteral("UPDATE %1 SET playcount = 0, skipcount = 0, lastplayed = -1 WHERE ROWID IN (%2)").arg(songs_table_, id_str_list.join(u',')));
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return false;
  }

  return true;

}

void CollectionBackend::DeleteAllAsync() {

  QMetaObject::invokeMethod(this, &CollectionBackend::DeleteAll, Qt::QueuedConnection);

}

void CollectionBackend::DeleteAll() {

  {
    QMutexLocker l(db_->Mutex());
    QSqlDatabase db(db_->Connect());
    ScopedSqlTransaction t(&db);
    if (!t.started()) return;

    {
      SqlQuery q(db);
      q.prepare(u"DELETE FROM "_s + songs_table_);
      if (!q.Exec()) {
        db_->ReportErrors(q);
        return;
      }
    }

    if (!t.Commit()) return;
  }

  Q_EMIT DatabaseReset();

  UpdateTotalSongCountAsync();
  UpdateTotalArtistCountAsync();
  UpdateTotalAlbumCountAsync();

}

SongList CollectionBackend::ExecuteQuery(const QString &sql, const QVariantList &bound_values) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  SqlQuery query(db);
  query.prepare(sql);
  for (const QVariant &v : bound_values) {
    query.addBindValue(v);
  }
  if (!query.Exec()) {
    db_->ReportErrors(query);
    return SongList();
  }

  SongList songs;
  while (query.next()) {
    Song song;
    song.InitFromQuery(query, true);
    songs << song;
  }

  return songs;

}

SongList CollectionBackend::GetSongsBy(const QString &artist, const QString &album, const QString &title) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  SongList songs;
  SqlQuery q(db);
  if (album.isEmpty()) {
    q.prepare(QStringLiteral("SELECT %1 FROM %2 WHERE artist = :artist COLLATE NOCASE AND title = :title COLLATE NOCASE").arg(Song::kRowIdColumnSpec, songs_table_));
  }
  else {
    q.prepare(QStringLiteral("SELECT %1 FROM %2 WHERE artist = :artist COLLATE NOCASE AND album = :album COLLATE NOCASE AND title = :title COLLATE NOCASE").arg(Song::kRowIdColumnSpec, songs_table_));
  }
  q.BindValue(u":artist"_s, artist);
  if (!album.isEmpty()) q.BindValue(u":album"_s, album);
  q.BindValue(u":title"_s, title);
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return SongList();
  }
  while (q.next()) {
    Song song(source_);
    song.InitFromQuery(q, true);
    songs << song;
  }

  return songs;

}

void CollectionBackend::UpdateLastPlayed(const QString &artist, const QString &album, const QString &title, const qint64 lastplayed) {

  // Lock before looking up the songs, so they can't be deleted, and their ROWID reused, before they are updated.
  QMutexLocker l(db_->Mutex());

  const SongList songs = GetSongsBy(artist, album, title);
  if (songs.isEmpty()) {
    qLog(Debug) << "Could not find a matching song in the database for" << artist << album << title;
    return;
  }

  QSqlDatabase db(db_->Connect());

  ScopedSqlTransaction transaction(&db);
  if (!transaction.started()) return;

  QStringList updated_ids;
  for (const Song &song : songs) {
    SqlQuery q(db);
    q.prepare(QStringLiteral("UPDATE %1 SET lastplayed = :lastplayed WHERE ROWID = :id AND lastplayed < :lastplayed_compare").arg(songs_table_));
    q.BindValue(u":lastplayed"_s, lastplayed);
    q.BindValue(u":lastplayed_compare"_s, lastplayed);
    q.BindValue(u":id"_s, song.id());
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
    if (q.numRowsAffected() > 0) {
      updated_ids << QString::number(song.id());
    }
  }

  if (!transaction.Commit()) return;

  if (updated_ids.isEmpty()) return;

  Q_EMIT SongsStatisticsChanged(GetSongsById(updated_ids, db));

}

void CollectionBackend::UpdatePlayCount(const QString &artist, const QString &title, const int playcount, const bool save_tags) {

  // Lock before looking up the songs, so they can't be deleted, and their ROWID reused, before they are updated.
  QMutexLocker l(db_->Mutex());

  const SongList songs = GetSongsBy(artist, QString(), title);
  if (songs.isEmpty()) {
    qLog(Debug) << "Could not find a matching song in the database for" << artist << title;
    return;
  }

  QSqlDatabase db(db_->Connect());

  ScopedSqlTransaction transaction(&db);
  if (!transaction.started()) return;

  // Only update and emit the songs that don't have the playcount already, so their tags are not saved again for nothing.
  QStringList updated_ids;
  for (const Song &song : songs) {
    SqlQuery q(db);
    q.prepare(QStringLiteral("UPDATE %1 SET playcount = :playcount WHERE ROWID = :id AND playcount != :playcount_compare").arg(songs_table_));
    q.BindValue(u":playcount"_s, playcount);
    q.BindValue(u":id"_s, song.id());
    q.BindValue(u":playcount_compare"_s, playcount);
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
    if (q.numRowsAffected() > 0) {
      updated_ids << QString::number(song.id());
    }
  }

  if (!transaction.Commit()) return;

  if (updated_ids.isEmpty()) return;

  Q_EMIT SongsStatisticsChanged(GetSongsById(updated_ids, db), save_tags);

}

void CollectionBackend::UpdateSongRating(const int id, const float rating, const bool save_tags) {

  if (id == -1) return;

  UpdateSongsRating(QList<int>() << id, rating, save_tags);

}

void CollectionBackend::UpdateSongsRating(const QList<int> &id_list, const float rating, const bool save_tags) {

  if (id_list.isEmpty()) return;

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  QStringList id_str_list;
  id_str_list.reserve(id_list.count());
  for (int i : id_list) {
    id_str_list << QString::number(i);
  }
  QString ids = id_str_list.join(u',');
  SqlQuery q(db);
  q.prepare(QStringLiteral("UPDATE %1 SET rating = :rating WHERE ROWID IN (%2)").arg(songs_table_, ids));
  q.BindValue(u":rating"_s, rating);
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return;
  }

  SongList new_song_list = GetSongsById(id_str_list, db);

  Q_EMIT SongsRatingChanged(new_song_list, save_tags);

}

void CollectionBackend::UpdateSongRatingAsync(const int id, const float rating, const bool save_tags) {
  QMetaObject::invokeMethod(this, "UpdateSongRating", Qt::QueuedConnection, Q_ARG(int, id), Q_ARG(float, rating), Q_ARG(bool, save_tags));
}

void CollectionBackend::UpdateSongsRatingAsync(const QList<int> &ids, const float rating, const bool save_tags) {
  QMetaObject::invokeMethod(this, "UpdateSongsRating", Qt::QueuedConnection, Q_ARG(QList<int>, ids), Q_ARG(float, rating), Q_ARG(bool, save_tags));
}

void CollectionBackend::UpdateSongsLyricsAsync(const SongList &lyrics_songs, const SongList &synced_lyrics_songs) {
  QMetaObject::invokeMethod(this, "UpdateSongsLyrics", Qt::QueuedConnection, Q_ARG(SongList, lyrics_songs), Q_ARG(SongList, synced_lyrics_songs));
}

// Updates only the lyrics and their storage type of lyrics_songs, and only the synchronized lyrics, their storage type and the LRC file mtime of synced_lyrics_songs.
// Other changes to the songs since they were loaded, including the other lyrics, are kept.
void CollectionBackend::UpdateSongsLyrics(const SongList &lyrics_songs, const SongList &synced_lyrics_songs) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  // Only update the columns of the changed lyrics, so other changes to the songs since they were loaded, like the playcount or the other lyrics, are not overwritten.
  // One transaction for all songs, instead of one for each song.
  ScopedSqlTransaction transaction(&db);
  if (!transaction.started()) return;

  QStringList song_ids;
  for (const bool synced : {false, true}) {
    const SongList &songs = synced ? synced_lyrics_songs : lyrics_songs;
    for (const Song &song : songs) {
      if (song.id() == -1) continue;
      SqlQuery q(db);
      if (synced) {
        q.prepare(QStringLiteral("UPDATE %1 SET synced_lyrics = :lyrics, synced_lyrics_storage_type = :storage_type, lrc_mtime = :lrc_mtime WHERE ROWID = :id").arg(songs_table_));
        q.BindStringValue(u":lyrics"_s, song.synced_lyrics());
        q.BindValue(u":storage_type"_s, static_cast<int>(song.synced_lyrics_storage_type()));
        q.BindValue(u":lrc_mtime"_s, song.lrc_mtime());
      }
      else {
        q.prepare(QStringLiteral("UPDATE %1 SET lyrics = :lyrics, lyrics_storage_type = :storage_type WHERE ROWID = :id").arg(songs_table_));
        q.BindStringValue(u":lyrics"_s, song.lyrics());
        q.BindValue(u":storage_type"_s, static_cast<int>(song.lyrics_storage_type()));
      }
      q.BindValue(u":id"_s, song.id());
      if (!q.Exec()) {
        db_->ReportErrors(q);
        // The transaction was rolled back, the updates after this would be committed one by one without being notified.
        if (!transaction.active()) return;
        continue;
      }
      const QString song_id = QString::number(song.id());
      if (!song_ids.contains(song_id)) song_ids << song_id;
    }
  }

  if (!transaction.Commit()) return;

  if (song_ids.isEmpty()) return;

  const SongList changed_songs = GetSongsById(song_ids, db);
  if (!changed_songs.isEmpty()) Q_EMIT SongsChanged(changed_songs);

}

// Sets the lyrics, or the synchronized lyrics when synced_lyrics is true, and where they are stored, empty lyrics clear them.
// With only_if_empty, the lyrics are only set if the song has none and they were not cleared, so lyrics found automatically do not replace lyrics added or cleared in the meantime.
void CollectionBackend::UpdateSongLyrics(const int id, const bool synced_lyrics, const QString &lyrics, const int storage_type, const bool only_if_empty, const bool save_tags) {

  if (id == -1) return;

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  // Only update the columns for these lyrics, so other changes to the song, like the playcount, are not overwritten.
  const QString lyrics_column = synced_lyrics ? u"synced_lyrics"_s : u"lyrics"_s;
  SqlQuery q(db);
  // Empty lyrics stored in the database are lyrics cleared on purpose, those are not empty in this sense.
  q.prepare(QStringLiteral("UPDATE %1 SET %2 = :lyrics, %2_storage_type = :storage_type WHERE ROWID = :id%3").arg(songs_table_, lyrics_column, only_if_empty ? QStringLiteral(" AND (%1 IS NULL OR %1 = '') AND %1_storage_type != :database_storage_type").arg(lyrics_column) : QString()));
  q.BindStringValue(u":lyrics"_s, lyrics);
  q.BindValue(u":storage_type"_s, storage_type);
  q.BindValue(u":id"_s, id);
  if (only_if_empty) {
    q.BindValue(u":database_storage_type"_s, static_cast<int>(Song::StorageType::Database));
  }
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return;
  }

  if (q.numRowsAffected() <= 0) {
    qLog(Debug) << "Song" << id << "already has lyrics or they were cleared, not saving the lyrics found";
    return;
  }

  const SongList new_song_list = GetSongsById(QStringList() << QString::number(id), db);

  // Only the lyrics given here are to be saved to the tags, not other lyrics deliberately stored in the database.
  Q_EMIT SongsLyricsChanged(new_song_list, save_tags && !synced_lyrics, save_tags && synced_lyrics);

}

void CollectionBackend::UpdateSongLyricsAsync(const int id, const bool synced_lyrics, const QString &lyrics, const Song::StorageType storage_type, const bool only_if_empty, const bool save_tags) {
  QMetaObject::invokeMethod(this, "UpdateSongLyrics", Qt::QueuedConnection, Q_ARG(int, id), Q_ARG(bool, synced_lyrics), Q_ARG(QString, lyrics), Q_ARG(int, static_cast<int>(storage_type)), Q_ARG(bool, only_if_empty), Q_ARG(bool, save_tags));
}

// Sets where the lyrics, or the synchronized lyrics when synced_lyrics is true, are stored, only if they are still the expected lyrics stored as expected.
void CollectionBackend::UpdateSongLyricsStorageType(const int id, const bool synced_lyrics, const QString &expected_lyrics, const int expected_storage_type, const int storage_type) {

  if (id == -1) return;

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  // Compare and set in one statement, so newer lyrics, or the same lyrics saved somewhere else in the meantime, for example from the tag editor, are not changed.
  const QString lyrics_column = synced_lyrics ? u"synced_lyrics"_s : u"lyrics"_s;
  SqlQuery q(db);
  q.prepare(QStringLiteral("UPDATE %1 SET %2_storage_type = :storage_type WHERE ROWID = :id AND %2 = :lyrics AND %2_storage_type = :expected_storage_type").arg(songs_table_, lyrics_column));
  q.BindValue(u":storage_type"_s, storage_type);
  q.BindValue(u":expected_storage_type"_s, expected_storage_type);
  q.BindValue(u":id"_s, id);
  q.BindStringValue(u":lyrics"_s, expected_lyrics);
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return;
  }

  if (q.numRowsAffected() <= 0) {
    qLog(Debug) << "Lyrics for song" << id << "changed or were saved elsewhere while saving them to the tags, not updating where they are stored";
    return;
  }

  const SongList new_song_list = GetSongsById(QStringList() << QString::number(id), db);

  Q_EMIT SongsLyricsChanged(new_song_list, false, false);

}

void CollectionBackend::UpdateSongLyricsStorageTypeAsync(const int id, const bool synced_lyrics, const QString &expected_lyrics, const Song::StorageType expected_storage_type, const Song::StorageType storage_type) {
  QMetaObject::invokeMethod(this, "UpdateSongLyricsStorageType", Qt::QueuedConnection, Q_ARG(int, id), Q_ARG(bool, synced_lyrics), Q_ARG(QString, expected_lyrics), Q_ARG(int, static_cast<int>(expected_storage_type)), Q_ARG(int, static_cast<int>(storage_type)));
}

void CollectionBackend::UpdateLastSeen(const int directory_id, const int expire_unavailable_songs_days) {

  {
    QMutexLocker l(db_->Mutex());
    QSqlDatabase db(db_->Connect());

    SqlQuery q(db);
    q.prepare(QStringLiteral("UPDATE %1 SET lastseen = :lastseen WHERE directory_id = :directory_id AND unavailable = 0").arg(songs_table_));
    q.BindValue(u":lastseen"_s, QDateTime::currentSecsSinceEpoch());
    q.BindValue(u":directory_id"_s, directory_id);
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
  }

  if (expire_unavailable_songs_days > 0) ExpireSongs(directory_id, expire_unavailable_songs_days);

}

void CollectionBackend::ExpireSongs(const int directory_id, const int expire_unavailable_songs_days) {

  SongList songs;
  {
    QMutexLocker l(db_->Mutex());
    QSqlDatabase db(db_->Connect());
    SqlQuery q(db);
    // The collection IDs of the playlist items are the IDs of the songs of their source, the songs of other sources can have the same IDs.
    q.prepare(QStringLiteral("SELECT %1 FROM %2 LEFT JOIN playlist_items ON playlist_items.type = :source AND %2.ROWID = playlist_items.collection_id WHERE %2.directory_id = :directory_id AND %2.unavailable = 1 AND %2.lastseen > 0 AND %2.lastseen < :time AND playlist_items.collection_id IS NULL").arg(Song::JoinSpec(songs_table_), songs_table_));
    q.BindValue(u":source"_s, static_cast<int>(source_));
    q.BindValue(u":directory_id"_s, directory_id);
    q.BindValue(u":time"_s, QDateTime::currentSecsSinceEpoch() - (expire_unavailable_songs_days * 86400LL));
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
    while (q.next()) {
      Song song(source_);
      song.InitFromQuery(q, true);
      songs << song;
    }
  }

  if (!songs.isEmpty()) DeleteSongs(songs);

}
