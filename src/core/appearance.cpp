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

#include <algorithm>

#include <QApplication>
#include <QCoreApplication>
#include <QObject>
#include <QPointer>
#include <QEvent>
#include <QWidget>
#include <QThread>
#include <QList>
#include <QMap>
#include <QPalette>
#include <QColor>
#include <QGuiApplication>
#include <QStyleHints>

#include "settings/settings.h"
#include "appearance.h"
#include "constants/appearancesettings.h"
#include "utilities/colorutils.h"

Appearance::Appearance(QObject *parent) : QObject(parent), system_palette_(QApplication::palette()), use_album_cover_color_set_(false) {

#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
  // Queued, so the system colors are updated first.
  QObject::connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, &Appearance::ColorSchemeChanged, Qt::QueuedConnection);
#endif

}

namespace {

bool IsTextColorRole(const QPalette::ColorRole color_role) {

  return color_role == QPalette::WindowText || color_role == QPalette::Text || color_role == QPalette::ButtonText || color_role == QPalette::BrightText || color_role == QPalette::PlaceholderText;

}

QPalette::ColorRole BackgroundRoleForTextRole(const QPalette::ColorRole color_role) {

  switch (color_role) {
    case QPalette::Text:
    case QPalette::PlaceholderText:
      return QPalette::Base;
    case QPalette::ButtonText:
      return QPalette::Button;
    default:
      return QPalette::Window;
  }

}

QColor DimmedTextColor(const QColor &text_color, const QColor &background_color) {

  return QColor((text_color.red() + background_color.red()) / 2, (text_color.green() + background_color.green()) / 2, (text_color.blue() + background_color.blue()) / 2);

}

// Returns the background color with the hue of the other color, the lightness is only changed a little.
QColor TintedColor(const QColor &background_color, const QColor &color) {

  // Black and white can't have a hue, so the range of the lightness is a bit smaller, which also keeps the difference between the backgrounds.
  const float lightness = 0.06F + background_color.lightnessF() * 0.91F;
  const float saturation = color.hslSaturationF() * (Utilities::IsColorDark(background_color) ? 0.4F : 0.6F);

  // The hue is negative for grays.
  return QColor::fromHslF(std::max(color.hslHueF(), 0.0F), saturation, lightness);

}

// When the system palette is set, the platform theme sets its own colors on some widgets, such as lists and buttons.
// Qt only updates them again when the palette of their window changes, which it doesn't when the same colors are set again, so update all widgets.
void UpdateWidgetPalettes() {

  const QWidgetList all_widgets = QApplication::allWidgets();
  const QList<QPointer<QWidget>> widgets(all_widgets.constBegin(), all_widgets.constEnd());
  for (const QPointer<QWidget> &widget : widgets) {
    if (widget) {
      QEvent event(QEvent::ApplicationPaletteChange);
      QCoreApplication::sendEvent(widget, &event);
    }
  }

}

}  // namespace

// The "central roles" from https://doc.qt.io/qt-6/qpalette.html, in the order shown in the settings page.
const QList<Appearance::ColorRole> &Appearance::ColorRoles() {

  static const QList<ColorRole> color_roles = {
    { QPalette::Window, QLatin1String(AppearanceSettings::kColorWindow) },
    { QPalette::WindowText, QLatin1String(AppearanceSettings::kColorWindowText) },
    { QPalette::Base, QLatin1String(AppearanceSettings::kColorBase) },
    { QPalette::AlternateBase, QLatin1String(AppearanceSettings::kColorAlternateBase) },
    { QPalette::Text, QLatin1String(AppearanceSettings::kColorText) },
    { QPalette::Button, QLatin1String(AppearanceSettings::kColorButton) },
    { QPalette::ButtonText, QLatin1String(AppearanceSettings::kColorButtonText) },
    { QPalette::BrightText, QLatin1String(AppearanceSettings::kColorBrightText) },
    { QPalette::PlaceholderText, QLatin1String(AppearanceSettings::kColorPlaceholderText) },
    { QPalette::ToolTipBase, QLatin1String(AppearanceSettings::kColorToolTipBase) },
    { QPalette::ToolTipText, QLatin1String(AppearanceSettings::kColorToolTipText) }
  };

  return color_roles;

}

// A suitable set of colors for a dark theme, keyed by palette role (covers all of ColorRoles()).
const QMap<QPalette::ColorRole, QColor> &Appearance::DarkColors() {

  static const QMap<QPalette::ColorRole, QColor> dark_colors = {
    { QPalette::Window, QColor(53, 53, 53) },
    { QPalette::WindowText, QColor(240, 240, 240) },
    { QPalette::Base, QColor(35, 35, 35) },
    { QPalette::AlternateBase, QColor(53, 53, 53) },
    { QPalette::Text, QColor(240, 240, 240) },
    { QPalette::Button, QColor(53, 53, 53) },
    { QPalette::ButtonText, QColor(240, 240, 240) },
    { QPalette::BrightText, QColor(255, 80, 80) },
    { QPalette::PlaceholderText, QColor(140, 140, 140) },
    { QPalette::ToolTipBase, QColor(53, 53, 53) },
    { QPalette::ToolTipText, QColor(240, 240, 240) }
  };

  return dark_colors;

}

void Appearance::LoadCustomPaletteColors() {

  Settings s;
  s.beginGroup(AppearanceSettings::kSettingsGroup);
  const bool use_custom_color_set = s.value(AppearanceSettings::kUseCustomColorSet).toBool();

  use_album_cover_color_set_ = s.value(AppearanceSettings::kUseAlbumCoverColorSet, false).toBool();

  if (use_album_cover_color_set_) {
    ApplyAlbumCoverColors(system_palette_);
  }
  else if (use_custom_color_set) {
    QMap<QPalette::ColorRole, QColor> colors;
    for (const ColorRole &color_role : ColorRoles()) {
      const QVariant value = s.value(color_role.settings_key);
      if (value.isValid()) {
        const QColor color = value.value<QColor>();
        if (color.isValid()) {
          colors.insert(color_role.role, color);
        }
      }
    }
    SetCustomPaletteColors(colors);
  }

  s.endGroup();

}

// Applies the given per-role colors on top of the current application palette.
void Appearance::SetCustomPaletteColors(const QMap<QPalette::ColorRole, QColor> &colors) {

  Q_ASSERT(QThread::currentThread() == qApp->thread());

  // Only set the active and inactive color groups here, the disabled color group is handled below so that disabled widgets still look greyed out with a custom color set.
  QPalette palette = QApplication::palette();
  for (QMap<QPalette::ColorRole, QColor>::const_iterator it = colors.constBegin(); it != colors.constEnd(); ++it) {
    if (it.value().isValid()) {
      palette.setColor(QPalette::Active, it.key(), it.value());
      palette.setColor(QPalette::Inactive, it.key(), it.value());
      if (!IsTextColorRole(it.key())) {
        palette.setColor(QPalette::Disabled, it.key(), it.value());
      }
    }
  }

  // Dim the text roles for the disabled color group by blending them with the corresponding background color.
  for (QMap<QPalette::ColorRole, QColor>::const_iterator it = colors.constBegin(); it != colors.constEnd(); ++it) {
    if (it.value().isValid() && IsTextColorRole(it.key())) {
      const QColor background_color = palette.color(QPalette::Disabled, BackgroundRoleForTextRole(it.key()));
      palette.setColor(QPalette::Disabled, it.key(), DimmedTextColor(it.value(), background_color));
    }
  }

  QApplication::setPalette(palette);
  UpdateWidgetPalettes();

}

QMap<QPalette::ColorRole, QColor> Appearance::AlbumCoverColors(const QPalette &palette, const QColor &color) {

  constexpr float kTextContrast = 7.0F;
  constexpr float kLinkContrast = 4.5F;
  constexpr float kHighlightedTextContrast = 4.5F;
  constexpr float kLowContrast = 3.0F;

  QMap<QPalette::ColorRole, QColor> colors;

  for (const QPalette::ColorRole role : {QPalette::Window, QPalette::Base, QPalette::AlternateBase, QPalette::Button, QPalette::ToolTipBase}) {
    colors.insert(role, TintedColor(palette.color(QPalette::Active, role), color));
  }

  const auto add_text_color = [&palette, &colors](const QPalette::ColorRole role, const QPalette::ColorRole background_role, const float contrast) {
    colors.insert(role, Utilities::ColorWithContrast(palette.color(QPalette::Active, role), colors.value(background_role), contrast));
  };
  add_text_color(QPalette::WindowText, QPalette::Window, kTextContrast);
  add_text_color(QPalette::Text, QPalette::Base, kTextContrast);
  add_text_color(QPalette::ButtonText, QPalette::Button, kTextContrast);
  add_text_color(QPalette::ToolTipText, QPalette::ToolTipBase, kTextContrast);
  add_text_color(QPalette::BrightText, QPalette::Window, kLowContrast);
  add_text_color(QPalette::Link, QPalette::Base, kLinkContrast);
  // The placeholder text of the system is often transparent, which the contrast doesn't take into account.
  colors.insert(QPalette::PlaceholderText, Utilities::ColorWithContrast(DimmedTextColor(colors.value(QPalette::Text), colors.value(QPalette::Base)), colors.value(QPalette::Base), kLowContrast));

  const QColor highlight_color = Utilities::ColorWithContrast(color, colors.value(QPalette::Base), kLowContrast);
  colors.insert(QPalette::Highlight, highlight_color);
  colors.insert(QPalette::HighlightedText, Utilities::ColorContrast(highlight_color, Qt::white) >= kHighlightedTextContrast ? QColor(Qt::white) : QColor(Qt::black));
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
  colors.insert(QPalette::Accent, highlight_color);
#endif

  return colors;

}

void Appearance::ApplyAlbumCoverColors(const QPalette &system_palette) const {

  // The current system colors can be different from the saved system palette, so get them by applying it.
  QApplication::setPalette(system_palette);
  if (album_cover_color_.isValid()) {
    SetCustomPaletteColors(AlbumCoverColors(QApplication::palette(), album_cover_color_));
  }
  else {
    UpdateWidgetPalettes();
  }

}

// Qt only updates the colors which are not set by the application, so the album cover colors are created again from the new system colors.
void Appearance::ColorSchemeChanged() {

  if (preview_album_cover_color_set_.value_or(use_album_cover_color_set_) && album_cover_color_.isValid()) {
    ApplyAlbumCoverColors(system_palette_);
  }

}

void Appearance::SetAlbumCoverColor(const QColor &color) {

  if (color == album_cover_color_) return;

  album_cover_color_ = color;
  if (preview_album_cover_color_set_.value_or(use_album_cover_color_set_)) {
    ApplyAlbumCoverColors(system_palette_);
  }

}
