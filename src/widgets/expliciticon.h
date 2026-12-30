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

#ifndef EXPLICITICON_H
#define EXPLICITICON_H

#include <QtGlobal>
#include <QString>
#include <QPixmap>

class QColor;
class QFont;
class QStyleOptionViewItem;

namespace ExplicitIcon {

bool IsEnabled();

QPixmap Pixmap(const int size, const QColor &color, const qreal device_pixel_ratio);
void InitStyleOption(QStyleOptionViewItem *option);

QString Marker();
QString MarkTitleVariable(const QString &format);
QString ReplaceMarkerWithImage(const QString &html, const QFont &font, const QColor &color, const qreal device_pixel_ratio);
QString ReplaceMarkerWithText(const QString &text);

}  // namespace ExplicitIcon

#endif  // EXPLICITICON_H
