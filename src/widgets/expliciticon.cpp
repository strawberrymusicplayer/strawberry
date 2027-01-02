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

#include "config.h"

#include <QtGlobal>
#include <QApplication>
#include <QWidget>
#include <QByteArray>
#include <QString>
#include <QBuffer>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QPalette>
#include <QColor>
#include <QFont>
#include <QFontMetrics>
#include <QIcon>
#include <QPainter>
#include <QPixmap>
#include <QPixmapCache>
#include <QRect>
#include <QSize>

#include "settings/settings.h"
#include "constants/playlistsettings.h"
#include "expliciticon.h"

using namespace Qt::Literals::StringLiterals;

namespace ExplicitIcon {

bool IsEnabled() {

  Settings s;
  s.beginGroup(PlaylistSettings::kSettingsGroup);
  return s.value(PlaylistSettings::kShowExplicit, PlaylistSettings::kDefaultShowExplicit).toBool();

}

// Returns a rounded box with the letter E cut out of it.
QPixmap Pixmap(const int size, const QColor &color, const qreal device_pixel_ratio) {

  const QString key = u"explicit-icon-%1-%2-%3"_s.arg(size).arg(color.name(QColor::HexArgb)).arg(device_pixel_ratio);
  QPixmap pixmap;
  if (QPixmapCache::find(key, &pixmap)) return pixmap;

  pixmap = QPixmap(QSize(size, size) * device_pixel_ratio);
  pixmap.setDevicePixelRatio(device_pixel_ratio);
  pixmap.fill(Qt::transparent);

  QColor box_color(color);
  box_color.setAlphaF(color.alphaF() * 0.7F);

  QFont font = QApplication::font();
  font.setPixelSize(qMax(1, qRound(size * 0.8)));
  font.setBold(true);

  const QRect rect(0, 0, size, size);
  QPainter p(&pixmap);
  p.setRenderHint(QPainter::Antialiasing);
  p.setPen(Qt::NoPen);
  p.setBrush(box_color);
  p.drawRoundedRect(rect, size * 0.2, size * 0.2);
  p.setCompositionMode(QPainter::CompositionMode_DestinationOut);
  p.setPen(Qt::black);
  p.setFont(font);
  p.drawText(rect, Qt::AlignCenter, u"E"_s);
  p.end();

  QPixmapCache::insert(key, pixmap);

  return pixmap;

}

// Adds the icon as the decoration of an item, so the style places it before the text, and moves the text and its editor.
// It's not higher than the text, so the row height is the same with and without it.
void InitStyleOption(QStyleOptionViewItem *option) {

  const int size = option->fontMetrics.ascent();
  const QPalette::ColorGroup color_group = option->state.testFlag(QStyle::State_Active) ? QPalette::Active : QPalette::Inactive;
  const QPalette::ColorRole color_role = option->state.testFlag(QStyle::State_Selected) ? QPalette::HighlightedText : QPalette::Text;
  const QPixmap pixmap = Pixmap(size, option->palette.color(color_group, color_role), option->widget ? option->widget->devicePixelRatioF() : qApp->devicePixelRatio());

  // The pixmap already has the color for the state, so it's also set for the selected mode, otherwise it's tinted with the highlight color.
  QIcon icon;
  icon.addPixmap(pixmap, QIcon::Normal);
  icon.addPixmap(pixmap, QIcon::Selected);

  option->features |= QStyleOptionViewItem::HasDecoration;
  option->icon = icon;
  option->decorationSize = QSize(size, size);
  option->decorationPosition = QStyleOptionViewItem::Left;
  option->decorationAlignment = Qt::AlignCenter;

}

// Marks where the icon is in a text, a character which Unicode reserves for internal use, so it's not in tags, and it isn't changed when the text is escaped.
QString Marker() { return QString(QChar(0xFDD0)); }

// Adds the marker before the title in a format with variables, a format without the title doesn't get the icon.
QString MarkTitleVariable(const QString &format) {

  const QString variable = u"%title%"_s;
  const qsizetype pos = format.indexOf(variable);
  if (pos == -1) return format;

  return QString(format).insert(pos, Marker());

}

QString ReplaceMarkerWithImage(const QString &html, const QFont &font, const QColor &color, const qreal device_pixel_ratio) {

  if (!html.contains(Marker())) return html;

  const int size = QFontMetrics(font).ascent();
  QByteArray data;
  QBuffer buffer(&data);
  buffer.open(QIODevice::WriteOnly);
  Pixmap(size, color, device_pixel_ratio).save(&buffer, "PNG");

  // The space doesn't break the line, so the icon is always on the same line as the start of the title.
  return QString(html).replace(Marker(), u"<img src=\"data:image/png;base64,%1\" width=\"%2\" height=\"%2\" style=\"vertical-align: middle;\" />&nbsp;"_s.arg(QString::fromLatin1(data.toBase64())).arg(size));

}

// For text which can't have images, like the window title and the notifications of the system.
QString ReplaceMarkerWithText(const QString &text) {
  return QString(text).replace(Marker(), u"🅴 "_s);
}

}  // namespace ExplicitIcon
