/*
 * Strawberry Music Player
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

#include <QString>

#include "filtertree.h"
#include "filtercolumn.h"
#include "core/song.h"
#include "constants/timeconstants.h"

using namespace Qt::Literals::StringLiterals;

FilterTree::FilterTree() = default;
FilterTree::~FilterTree() = default;

QVariant FilterTree::DataFromColumn(const FilterColumn filter_column, const Song &song) {

  switch (filter_column) {
    case FilterColumn::AlbumArtist:
      return song.effective_albumartist();
    case FilterColumn::AlbumArtistSort:
      return song.effective_albumartistsort();
    case FilterColumn::Artist:
      return song.artist();
    case FilterColumn::ArtistSort:
      return song.effective_artistsort();
    case FilterColumn::Album:
      return song.album();
    case FilterColumn::AlbumSort:
      return song.effective_albumsort();
    case FilterColumn::Title:
      return song.PrettyTitle();
    case FilterColumn::TitleTag:
      return song.title();
    case FilterColumn::TitleSort:
      return song.effective_titlesort();
    case FilterColumn::Composer:
      return song.composer();
    case FilterColumn::ComposerSort:
      return song.effective_composersort();
    case FilterColumn::Performer:
      return song.performer();
    case FilterColumn::PerformerSort:
      return song.effective_performersort();
    case FilterColumn::Grouping:
      return song.grouping();
    case FilterColumn::Genre:
      return song.genre();
    case FilterColumn::Comment:
      return song.comment();
    case FilterColumn::Track:
      return song.track();
    case FilterColumn::Disc:
      return song.disc();
    case FilterColumn::Year:
      return song.year();
    case FilterColumn::OriginalYear:
      return song.effective_originalyear();
    case FilterColumn::FileType:
      return song.TextForFiletype();
    case FilterColumn::Compilation:
      return song.is_compilation() ? 1 : 0;
    case FilterColumn::Length:{
      // Whole seconds, truncated like the length is shown, so searching for the shown length matches it.
      // An unknown length is -1, which is kept, so it doesn't become 0.
      const qint64 length_nanosec = song.length_nanosec();
      return length_nanosec < 0 ? length_nanosec : length_nanosec / kNsecPerSec;
    }
    case FilterColumn::Samplerate:
      return song.samplerate();
    case FilterColumn::Bitdepth:
      return song.bitdepth();
    case FilterColumn::Bitrate:
      return song.bitrate();
    case FilterColumn::Rating:
      // A song which is not rated has a rating of -1, or 0 when the rating was cleared.
      return song.rating() <= 0.0F ? -1.0F : song.rating();
    case FilterColumn::Playcount:
      return song.playcount();
    case FilterColumn::Skipcount:
      return song.skipcount();
    case FilterColumn::Filename:
      return song.basefilename();
    case FilterColumn::URL:
      return song.display_url().toString();
    case FilterColumn::Unknown:
      break;
  }

  return QVariant();

}
