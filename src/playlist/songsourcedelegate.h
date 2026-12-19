/*
 * Strawberry Music Player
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

#ifndef SONGSOURCEDELEGATE_H
#define SONGSOURCEDELEGATE_H

#include "config.h"

#include <QObject>
#include <QStyleOptionViewItem>
#include <QModelIndex>
#include <QVariant>
#include <QString>
#include <QLocale>
#include <QPixmap>
#include <QSize>

#include "core/song.h"
#include "playlistdelegatebase.h"

class QPainter;

class SongSourceDelegate : public PlaylistDelegateBase {
  Q_OBJECT

 public:
  explicit SongSourceDelegate(QObject *parent);
  QString displayText(const QVariant &value, const QLocale &locale) const override;
  void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &idx) const override;

 private:
  QPixmap LookupPixmap(const Song::Source source, const QSize size, const qreal device_pixel_ratio) const;
};

#endif  // SONGSOURCEDELEGATE_H
