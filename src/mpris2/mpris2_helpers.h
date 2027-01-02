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

#ifndef MPRIS2_HELPERS_H
#define MPRIS2_HELPERS_H

#include "config.h"

#include <QObject>
#include <QVariantMap>
#include <QDate>
#include <QDateTime>
#include <QString>
#include <QStringList>
#include <QDBusObjectPath>

namespace MPRIS2_Helpers {

inline void AddMetadata(const QString &key, const QString &metadata, QVariantMap &map) {
  if (!metadata.isEmpty()) map[key] = metadata;
}

inline void AddMetadataAsList(const QString &key, const QString &metadata, QVariantMap &map) {
  if (!metadata.isEmpty()) map[key] = QStringList() << metadata;
}

inline void AddMetadata(const QString &key, int metadata, QVariantMap &map) {
  if (metadata > 0) map[key] = metadata;
}

inline void AddMetadata(const QString &key, qint64 metadata, QVariantMap &map) {
  if (metadata > 0) map[key] = metadata;
}

inline void AddMetadata(const QString &key, double metadata, QVariantMap &map) {
  if (metadata != 0.0) map[key] = metadata;
}

inline void AddMetadata(const QString &key, const QDateTime &metadata, QVariantMap &map) {
  if (metadata.isValid()) map[key] = metadata;
}

inline void AddMetadata(const QString &key, const QDBusObjectPath &metadata, QVariantMap &map) {
  if (metadata.path().length() > 0) map[key] = QVariant::fromValue<QDBusObjectPath>(metadata);
}

inline QString AsMPRISDateTimeType(const qint64 time) {

  if (time <= 0) return QString();

  const QDateTime date_time = QDateTime::fromSecsSinceEpoch(time);
  return date_time.toOffsetFromUtc(date_time.offsetFromUtc()).toString(Qt::ISODate);

}

inline QString YearAsMPRISDateTimeType(const int year) {

  if (year <= 0 || year > 9999) return QString();

  return QDate(year, 1, 1).toString(Qt::ISODate) + QLatin1String("T00:00:00");

}

}  // namespace MPRIS2_Helpers

#endif  // MPRIS2_HELPERS_H
