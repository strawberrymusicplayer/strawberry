/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2018-2024, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef MIMEDATA_H
#define MIMEDATA_H

#include <QMimeData>
#include <QString>

class MimeData : public QMimeData {
  Q_OBJECT

 public:
  explicit MimeData(const bool clear = false, const bool play_now = false, const bool enqueue = false, const bool enqueue_next_now = false, const bool open_in_new_playlist = false, QObject *parent = nullptr);

  bool override_user_settings_;

  bool clear_first_;

  bool play_now_;

  bool enqueue_now_;

  bool enqueue_next_now_;

  bool open_in_new_playlist_;

  QString name_for_new_playlist_;

  bool from_doubleclick_;

  QString get_name_for_new_playlist() const;
};

#endif  // MIMEDATA_H
