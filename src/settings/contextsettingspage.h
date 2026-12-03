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

class SettingsDialog;
class Ui_ContextSettingsPage;

class ContextSettingsPage : public SettingsPage {
  Q_OBJECT

 public:
  explicit ContextSettingsPage(SettingsDialog *dialog, QWidget *parent = nullptr);
  ~ContextSettingsPage() override;

  void Load() override;
  void Save() override;

 public Q_SLOTS:
  // The settings which can be changed outside the settings dialog while it's open.
  void SetSearchCoverAuto(const bool search_cover_auto);
  void SetEnabled(const QString &setting, const bool enabled);

 private Q_SLOTS:
  void InsertVariableFirstLine(QAction *action);
  void InsertVariableSecondLine(QAction *action);
  static void ShowMenuTooltip(QAction *action);
  void HeadlineFontChanged();
  void NormalFontChanged();
  void SelectSyncedLyricsColor();
  void UpdateSyncedLyricsColor();
  void UpdateSyncedLyricsNotHighlighted();
  void UpdateSyncedLyricsStyleEnabled();

 private:
  Ui_ContextSettingsPage *ui_;
  QHash<QString, QCheckBox*> checkboxes_;
  QColor synced_lyrics_color_;
};

#endif  // CONTEXTSETTINGSPAGE_H
