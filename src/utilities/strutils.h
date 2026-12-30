/*
 * Strawberry Music Player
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

#ifndef STRUTILS_H
#define STRUTILS_H

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QMetaObject>
#include <QSize>
#include <QLocale>

namespace Utilities {

QString PrettySize(const quint64 bytes, const QLocale &locale = QLocale());
QString PrettySize(const QSize size);

QString PathWithoutFilenameExtension(const QString &filename);
QString FiddleFileExtension(const QString &filename, const QString &new_extension);

QString DecodeHtmlEntities(const QString &text);

const char *EnumToString(const QMetaObject &meta, const char *name, int value);

QStringList Prepend(const QString &text, const QStringList &list);
QStringList Updateify(const QStringList &list);

QString StringListToHTML(const QStringList &string_list);

QString UrlForLog(const QUrl &url);
QString UrlForLog(const QByteArray &url);
QByteArray UrlForGStreamer(const QUrl &url);

QString RedactUrls(const QString &text);

QString RedactUrls(const QString &text, const QUrl &url);

}  // namespace Utilities

#endif  // STRUTILS_H
