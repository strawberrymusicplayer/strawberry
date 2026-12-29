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

#ifndef SCOPEDIOOBJECT_H
#define SCOPEDIOOBJECT_H

#include <QtGlobal>

#include <IOKit/IOKitLib.h>

// Releases an IOKit object when it goes out of scope.
// io_object_t, io_service_t, io_iterator_t etc. are all typedef'd to unsigned int, hence the lack of templating here.
class ScopedIOObject {
 public:
  explicit ScopedIOObject(io_object_t object = 0);
  ~ScopedIOObject();

  io_object_t get() const;

 private:
  io_object_t object_;

  Q_DISABLE_COPY(ScopedIOObject)
};

#endif  // SCOPEDIOOBJECT_H
