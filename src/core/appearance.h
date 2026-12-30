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

#ifndef APPEARANCE_H
#define APPEARANCE_H

#include "config.h"

#include <optional>

#include <QObject>
#include <QList>
#include <QMap>
#include <QString>
#include <QColor>
#include <QPalette>

class Appearance : public QObject {
  Q_OBJECT
  Q_DISABLE_COPY_MOVE(Appearance)

 public:
  explicit Appearance(QObject *parent = nullptr);

  struct ColorRole {
    QPalette::ColorRole role;
    QString settings_key;
  };

  static const QList<ColorRole> &ColorRoles();

  static const QMap<QPalette::ColorRole, QColor> &DarkColors();

  const QString &default_style() const { return default_style_; }
  void set_default_style(const QString &style) { default_style_ = style; }

  const QPalette &system_palette() const { return system_palette_; }
  void set_system_palette(const QPalette &palette) { system_palette_ = palette; }

  void LoadCustomPaletteColors();

  static void SetCustomPaletteColors(const QMap<QPalette::ColorRole, QColor> &colors);

  // Returns the colors of the palette tinted with the color of an album cover, the palette stays light or dark, and the text is readable.
  static QMap<QPalette::ColorRole, QColor> AlbumCoverColors(const QPalette &palette, const QColor &color);

  // Applies the system palette tinted with the color of the album cover of the playing song, or as it is when there is no album cover.
  void ApplyAlbumCoverColors(const QPalette &system_palette) const;

  // Whether the album cover colors are used, this is the saved setting.
  void set_use_album_cover_color_set(const bool use_album_cover_color_set) { use_album_cover_color_set_ = use_album_cover_color_set; }

  // Whether the album cover colors are used for the preview in the settings, instead of the saved setting, until it's reset.
  void set_preview_album_cover_color_set(const std::optional<bool> preview_album_cover_color_set) { preview_album_cover_color_set_ = preview_album_cover_color_set; }

 public Q_SLOTS:
  // The color of the album cover of the playing song, invalid when there is none.
  void SetAlbumCoverColor(const QColor &color);

 private:
  void ColorSchemeChanged();

  QString default_style_;
  QPalette system_palette_;
  bool use_album_cover_color_set_;
  std::optional<bool> preview_album_cover_color_set_;
  QColor album_cover_color_;
};

#endif  // APPEARANCE_H
