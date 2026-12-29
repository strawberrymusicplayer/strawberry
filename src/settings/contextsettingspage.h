/*
 * Strawberry Music Player
 * This code was part of Clementine.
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

#ifndef CONTEXTSETTINGSPAGE_H
#define CONTEXTSETTINGSPAGE_H

#include "config.h"

#include <QObject>
#include <QHash>
#include <QColor>
#include <QString>

#include "settingspage.h"

class QAction;
class QCheckBox;
class QDoubleSpinBox;
class QFontComboBox;
class QLabel;
class QPushButton;

class Settings;
class SettingsDialog;
class Ui_ContextSettingsPage;

class ContextSettingsPage : public SettingsPage {
  Q_OBJECT

 public:
  explicit ContextSettingsPage(SettingsDialog *dialog, QWidget *parent = nullptr);
  ~ContextSettingsPage() override;

  void Load() override;
  void Save() override;

 private Q_SLOTS:
  void InsertVariableFirstLine(QAction *action);
  void InsertVariableSecondLine(QAction *action);
  static void ShowMenuTooltip(QAction *action);
  void HeadlineFontChanged();
  void NormalFontChanged();
  void UpdateSyncedLyricsStyle();
  void UpdateTranslatedLyricsStyle();
  void UpdateCurrentTranslatedLyricsStyle();
  void UpdateSyncedLyricsNotHighlighted();
  void UpdateSyncedLyricsStyleEnabled();

 private:
  // The widgets and settings for the style of a kind of lyrics line, the currently playing or the translated lines.
  struct LyricsStyle {
    QCheckBox *checkbox_custom_font;
    QLabel *label_font;
    QFontComboBox *font;
    QLabel *label_font_size;
    QDoubleSpinBox *font_size;
    QCheckBox *checkbox_bold;
    QCheckBox *checkbox_italic;
    QCheckBox *checkbox_underline;
    QCheckBox *checkbox_system_color;
    QLabel *label_color;
    QPushButton *select_color;
    QLabel *preview;
    const char *font_key;
    const char *font_size_key;
    const char *color_key;
    // Invalid when no color was chosen, then the system text color is shown, and no color is saved, so it follows the theme.
    QColor color;
  };

  void LoadLyricsStyle(const Settings &s, LyricsStyle &style);
  static void SaveLyricsStyle(Settings &s, const LyricsStyle &style);
  void SelectLyricsColor(LyricsStyle &style);
  void UpdateLyricsStyle(const LyricsStyle &style);

 private:
  Ui_ContextSettingsPage *ui_;
  QHash<QString, QCheckBox*> checkboxes_;
  // Whether the checkboxes are checked when the settings are not saved yet.
  QHash<QString, bool> checkboxes_default_;
  LyricsStyle synced_lyrics_style_;
  LyricsStyle translated_lyrics_style_;
  LyricsStyle current_translated_lyrics_style_;
};

#endif  // CONTEXTSETTINGSPAGE_H
