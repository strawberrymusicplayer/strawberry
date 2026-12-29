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

#ifndef EBUR128LOUDNESSRANGELUITEMDELEGATE_H
#define EBUR128LOUDNESSRANGELUITEMDELEGATE_H

#include "config.h"

#include <QObject>
#include <QVariant>
#include <QString>
#include <QLocale>

#include "playlistdelegatebase.h"

class Ebur128LoudnessRangeLUItemDelegate : public PlaylistDelegateBase {
  Q_OBJECT

 public:
  explicit Ebur128LoudnessRangeLUItemDelegate(QObject *parent) : PlaylistDelegateBase(parent) {}
  QString displayText(const QVariant &value, const QLocale &locale) const override;
};

#endif  // EBUR128LOUDNESSRANGELUITEMDELEGATE_H
