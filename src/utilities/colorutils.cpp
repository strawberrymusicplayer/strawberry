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

#include <algorithm>
#include <cmath>

#include <QString>
#include <QColor>
#include <QPalette>

#include "colorutils.h"

namespace Utilities {

namespace {

// Colors below this relative luminance are dark.
// The point where a color has the same contrast ratio to black and white is 0.179, but that treats common accent colors like #0078d4 and #3584e4 as light, even if they are normally used with white text.
constexpr float kDarkRelativeLuminance = 0.25F;

// Converts a gamma encoded sRGB channel to linear light.
float LinearChannel(const float channel) {

  return channel <= 0.04045F ? channel / 12.92F : std::pow((channel + 0.055F) / 1.055F, 2.4F);

}

// Returns the relative luminance of the color as defined by WCAG, from 0 for black to 1 for white.
float RelativeLuminance(const QColor &color) {

  return 0.2126F * LinearChannel(color.redF()) + 0.7152F * LinearChannel(color.greenF()) + 0.0722F * LinearChannel(color.blueF());

}

}  // namespace

QString ColorToRgba(const QColor &c) {

  return QStringLiteral("rgba(%1, %2, %3, %4)").arg(c.red()).arg(c.green()).arg(c.blue()).arg(c.alpha());

}

// Returns true if the color is dark, based on its relative luminance.
bool IsColorDark(const QColor &color) {

  return RelativeLuminance(color) < kDarkRelativeLuminance;

}

// Returns true if the palette is dark, meaning the text has a higher relative luminance than the background.
bool IsPaletteDark(const QPalette &palette, const QPalette::ColorRole background_role, const QPalette::ColorRole text_role) {

  return RelativeLuminance(palette.color(text_role)) > RelativeLuminance(palette.color(background_role));

}

// Returns the difference between two colors, from 0 for the same color to 1 for black and white.
// For grays this is the lightness difference, but it also includes differences in hue and saturation.
float ColorDifference(const QColor &color1, const QColor &color2) {

  const float red = color1.redF() - color2.redF();
  const float green = color1.greenF() - color2.greenF();
  const float blue = color1.blueF() - color2.blueF();

  return std::sqrt((red * red + green * green + blue * blue) / 3.0F);

}

float ColorContrast(const QColor &color1, const QColor &color2) {

  const float luminance1 = RelativeLuminance(color1);
  const float luminance2 = RelativeLuminance(color2);

  return (std::max(luminance1, luminance2) + 0.05F) / (std::min(luminance1, luminance2) + 0.05F);

}

QColor ColorWithContrast(const QColor &color, const QColor &other_color, const float contrast) {

  if (!color.isValid() || ColorContrast(color, other_color) >= contrast) return color;

  float h = 0, s = 0, l = 0;
  color.getHslF(&h, &s, &l);
  // The hue is negative for grays.
  h = std::max(h, 0.0F);

  constexpr int kSteps = 100;
  for (int i = 1; i <= kSteps; ++i) {
    const float change = static_cast<float>(i) / kSteps;
    for (const float lightness : {l + change, l - change}) {
      if (lightness < 0.0F || lightness > 1.0F) continue;
      const QColor changed_color = QColor::fromHslF(h, s, lightness);
      if (ColorContrast(changed_color, other_color) >= contrast) return changed_color;
    }
  }

  // The contrast can't be reached with any color, so use the color with the most contrast.
  return ColorContrast(Qt::white, other_color) > ColorContrast(Qt::black, other_color) ? QColor(Qt::white) : QColor(Qt::black);

}

}  // namespace Utilities
