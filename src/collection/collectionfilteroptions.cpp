/*
 * Strawberry Music Player
 * Copyright 2023-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QtGlobal>
#include <QDateTime>

#include "core/song.h"

#include "collectionfilteroptions.h"

CollectionFilterOptions::CollectionFilterOptions() : filter_mode_(FilterMode::All), max_age_(-1), max_age_cutoff_(0), min_rating_(-1.0F), file_type_filter_(FileTypeFilter::All) {}

void CollectionFilterOptions::set_max_age(const int max_age) {

  max_age_ = max_age;
  max_age_cutoff_ = QDateTime::currentSecsSinceEpoch() - max_age;

}

bool CollectionFilterOptions::Matches(const Song &song) const {

  if (filter_mode_ == FilterMode::Untagged && !song.artist().isEmpty() && !song.album().isEmpty() && !song.title().isEmpty()) return false;

  if (max_age_ != -1 && song.ctime() <= max_age_cutoff_) return false;

  if (min_rating_ >= 0.0F) {
    if (song.rating() <= min_rating_) return false;
  }

  if (file_type_filter_ == FileTypeFilter::Audio && song.filetype() == Song::FileType::MIDI) return false;
  if (file_type_filter_ == FileTypeFilter::MIDI && song.filetype() != Song::FileType::MIDI) return false;

  if (!filter_text_.isNull()) {
    return song.albumartist().contains(filter_text_, Qt::CaseInsensitive) || song.artist().contains(filter_text_, Qt::CaseInsensitive) || song.album().contains(filter_text_, Qt::CaseInsensitive) || song.title().contains(filter_text_, Qt::CaseInsensitive);
  }

  return true;

}
