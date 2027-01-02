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

#ifndef FILTERPARSERSEARCHTERMCOMPARATOR_H
#define FILTERPARSERSEARCHTERMCOMPARATOR_H

#include <QVariant>

class FilterParserSearchTermComparator {
 public:
  explicit FilterParserSearchTermComparator();
  virtual ~FilterParserSearchTermComparator();
  virtual bool Matches(const QVariant &value) const = 0;

 protected:
  static int RoundedRating(const float rating);

 private:
  Q_DISABLE_COPY(FilterParserSearchTermComparator)
};

#endif  // FILTERPARSERSEARCHTERMCOMPARATOR_H
