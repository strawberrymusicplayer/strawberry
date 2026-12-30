/*
 * Strawberry Music Player
 * Copyright 2026, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef URLUTILS_H
#define URLUTILS_H

#include <QByteArray>
#include <QString>
#include <QUrl>

namespace Utilities {

QString UrlForLog(const QUrl &url);
QString UrlForLog(const QByteArray &url);

QByteArray UrlForGStreamer(const QUrl &url);

QString RedactUrls(const QString &text);
QString RedactUrls(const QString &text, const QUrl &url);

QUrl CDDAUrlFromDevice(const QString &device);
QString CDDADeviceFromUrlPath(const QString &path);

}  // namespace Utilities

#endif  // URLUTILS_H
