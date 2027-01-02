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

#include <algorithm>

#include "filterparsersearchtermcomparator.h"

FilterParserSearchTermComparator::FilterParserSearchTermComparator() = default;

FilterParserSearchTermComparator::~FilterParserSearchTermComparator() = default;

// Returns the rating as the number of half stars it's shown with, from 0 to 10, so ratings in between, like from tags written by other programs, are compared like they are shown.
// It's the same as in smart playlists, where songs which are not rated also have 0 stars.
int FilterParserSearchTermComparator::RoundedRating(const float rating) {
  return static_cast<int>((std::min(std::max(0.0F, rating), 1.0F) + 0.05F) * 10.0F);
}
