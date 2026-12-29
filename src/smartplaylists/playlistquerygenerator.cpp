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

#include "config.h"

#include <QIODevice>
#include <QDataStream>
#include <QByteArray>
#include <QList>
#include <QString>
#include <QVariantList>
#include <QThread>
#include <QMutex>
#include <QMutexLocker>
#include <QCoreApplication>

#include "playlistquerygenerator.h"
#include "collection/collectionbackend.h"

PlaylistQueryGenerator::PlaylistQueryGenerator(QObject *parent) : PlaylistGenerator(parent), dynamic_(false), current_pos_(0) {}

PlaylistQueryGenerator::PlaylistQueryGenerator(const QString &name, const SmartPlaylistSearch &search, const bool dynamic, QObject *parent)
    : PlaylistGenerator(parent),
      search_(search),
      dynamic_(dynamic),
      current_pos_(0) {

  set_name(name);

}

void PlaylistQueryGenerator::Load(const SmartPlaylistSearch &search) {

  QMutexLocker l(&mutex_);
  search_ = search;
  dynamic_ = false;

  QMutexLocker l_state(&mutex_state_);
  previous_ids_.clear();
  current_pos_ = 0;

}

void PlaylistQueryGenerator::Load(const QByteArray &data) {

  QMutexLocker l(&mutex_);
  QDataStream s(data);
  s >> search_;
  s >> dynamic_;

  // The state is missing in data saved by older versions.
  QList<int> previous_ids;
  qint32 current_pos = 0;
  if (dynamic_ && !s.atEnd()) {
    s >> previous_ids >> current_pos;
    if (s.status() != QDataStream::Ok || current_pos < 0) {
      previous_ids.clear();
      current_pos = 0;
    }
  }

  QMutexLocker l_state(&mutex_state_);
  previous_ids_ = previous_ids;
  current_pos_ = current_pos;

}

QByteArray PlaylistQueryGenerator::Save() const {

  QByteArray ret;
  QDataStream s(&ret, QIODevice::WriteOnly);
  s << search_;
  s << dynamic_;

  // Save the state too, so a dynamic playlist continues with the next songs when it's restored.
  // Older versions ignore the data after the settings.
  if (dynamic_) {
    QMutexLocker l_state(&mutex_state_);
    s << previous_ids_ << static_cast<qint32>(current_pos_);
  }

  return ret;

}

PlaylistItemPtrList PlaylistQueryGenerator::Generate() {

  QMutexLocker l(&mutex_);
  {
    QMutexLocker l_state(&mutex_state_);
    previous_ids_.clear();
    current_pos_ = 0;
  }
  return GenerateMoreLocked(0);

}

PlaylistItemPtrList PlaylistQueryGenerator::GenerateMore(const int count) {

  QMutexLocker l(&mutex_);
  return GenerateMoreLocked(count);

}

PlaylistItemPtrList PlaylistQueryGenerator::GenerateMoreLocked(const int count) {

  SmartPlaylistSearch search_copy = search_;
  if (count > 0) {
    search_copy.limit_ = count;
  }
  const int limit = search_copy.limit_;

  // In random order exclude the songs already added, in sorted order continue after them instead.
  // Doing both would skip as many songs as were already added, since the offset counts the rows after excluding them.
  const bool random = search_copy.sort_type_ == SmartPlaylistSearch::SortType::Random;
  {
    QMutexLocker l_state(&mutex_state_);
    if (random) {
      search_copy.id_not_in_ = previous_ids_;
    }
    else {
      search_copy.first_item_ = current_pos_;
      // Songs which were already added are skipped below, so get enough songs to still return the requested number, otherwise the dynamic playlist would end when all of them are skipped.
      if (limit > 0) {
        search_copy.limit_ += static_cast<int>(previous_ids_.count());
      }
    }
  }

  QVariantList bound_values;
  const QString sql = search_copy.ToSql(collection_backend_->songs_table(), bound_values);
  const SongList songs = collection_backend_->ExecuteQuery(sql, bound_values);

  // When called in a concurrent thread, close the unique DB connection.
  if (QThread::currentThread() != collection_backend_->thread() && QThread::currentThread() != QCoreApplication::instance()->thread()) {
    collection_backend_->Close();
  }

  QMutexLocker l_state(&mutex_state_);

  PlaylistItemPtrList items;
  items.reserve(songs.count());
  for (const Song &song : songs) {
    // The limit can be -1 for no limit.
    if (limit > 0 && items.count() >= limit) break;
    // Continue after the songs that were added or skipped.
    if (!random) ++current_pos_;
    // In sorted order the offset can return a song that was already added, when songs earlier in the order were added to the collection after the previous call, so skip those.
    if (previous_ids_.contains(song.id())) continue;
    items << PlaylistItem::NewFromSong(song);
    previous_ids_ << song.id();

    if (previous_ids_.count() > GetDynamicFuture() + GetDynamicHistory()) {
      previous_ids_.removeFirst();
    }
  }

  return items;

}
