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

#include <algorithm>

#include <QtGlobal>
#include <QApplication>
#include <QWidget>
#include <QString>
#include <QColor>
#include <QList>

#include "styleutils.h"

using namespace Qt::StringLiterals;

namespace Utilities {

namespace {

QColor g_style_base_color;
QColor g_style_requested_base_color;

// Multiplies the saturation or value of a color by the factor, which can be higher than the maximum.
int MultiplyColorComponent(const int component, const float factor) {
  return static_cast<int>(std::min(static_cast<float>(component) * factor, 255.0F));
}

}  // namespace

bool StyleHasCustomPaletteColorsSupport(const QString &style_name) {

#if defined(Q_OS_WIN32)
  return style_name.compare(u"windows"_s, Qt::CaseInsensitive) != 0 && style_name.compare(u"windowsvista"_s, Qt::CaseInsensitive) != 0 && style_name.compare(u"windows11"_s, Qt::CaseInsensitive) != 0;
#elif defined(Q_OS_MACOS)
  return style_name.compare(u"macos"_s, Qt::CaseInsensitive) != 0;
#else
  return style_name.compare(u"breeze"_s, Qt::CaseInsensitive) != 0;
#endif

}

bool StyleHasDarkModeSupport(const QString &style_name) {

#if defined(Q_OS_WIN32)
  return style_name.compare(u"windows"_s, Qt::CaseInsensitive) == 0 || style_name.compare(u"windows11"_s, Qt::CaseInsensitive) == 0;
#elif defined(Q_OS_MACOS)
  return style_name.compare(u"macos"_s, Qt::CaseInsensitive) == 0;
#else
  Q_UNUSED(style_name)
  return false;
#endif

}

void SetStyleBaseColor(const QColor &requested_color) {

  g_style_requested_base_color = requested_color;

  QColor color;
  color.setHsv(requested_color.hue(), static_cast<int>(static_cast<float>(requested_color.saturation()) * 0.7F), 64 + requested_color.value() / 3);

  if (color.isValid() && color != g_style_base_color) {
    g_style_base_color = color;
    const QList<QWidget*> widgets = QApplication::topLevelWidgets();
    for (QWidget *widget : widgets) {
      widget->update();
    }
  }

}

QColor StyleRequestedBaseColor() {
  return g_style_requested_base_color;
}

QColor StyleBaseColor() {
  return g_style_base_color;
}

QColor StyleHighlightColor() {

  QColor color = g_style_base_color;
  color.setHsv(color.hue(), color.saturation(), MultiplyColorComponent(color.value(), 1.16F));

  return color;

}

QColor StyleShadowColor() {

  QColor color = g_style_base_color;
  color.setHsv(color.hue(), MultiplyColorComponent(color.saturation(), 1.1F), MultiplyColorComponent(color.value(), 0.70F));

  return color;

}

QColor StyleBorderColor() {

  QColor color = g_style_base_color;
  color.setHsv(color.hue(), color.saturation(), color.value() / 2);

  return color;

}

QColor StylePanelTextColor() {
  return Qt::white;
}

}  // namespace Utilities
