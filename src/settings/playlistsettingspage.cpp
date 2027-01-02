/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2019-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QVariant>
#include <QCheckBox>
#include <QRadioButton>
#include <QSpinBox>

#include "core/iconloader.h"
#include "constants/playlistsettings.h"
#include "settings.h"
#include "settingspage.h"
#include "playlistsettingspage.h"
#include "ui_playlistsettingspage.h"

using namespace Qt::Literals::StringLiterals;
using namespace PlaylistSettings;

class SettingsDialog;

PlaylistSettingsPage::PlaylistSettingsPage(SettingsDialog *dialog, QWidget *parent)
    : SettingsPage(dialog, parent),
      ui_(new Ui_PlaylistSettingsPage) {

  ui_->setupUi(this);
  setWindowIcon(IconLoader::Load(u"document-new"_s, true, 0, 32));

}

PlaylistSettingsPage::~PlaylistSettingsPage() {
  delete ui_;
}

void PlaylistSettingsPage::Load() {

  Settings s;
  s.beginGroup(kSettingsGroup);

  ui_->checkbox_alternating_row_colors->setChecked(s.value(kAlternatingRowColors, kDefaultAlternatingRowColors).toBool());
  ui_->checkbox_barscurrenttrack->setChecked(s.value(kShowBars, kDefaultShowBars).toBool());

  ui_->checkbox_glowcurrenttrack->setEnabled(ui_->checkbox_barscurrenttrack->isChecked());
  ui_->checkbox_glowcurrenttrack->setChecked(s.value(kGlowEffect, kDefaultGlowEffect).toBool());

  ui_->checkbox_show_explicit->setChecked(s.value(kShowExplicit, kDefaultShowExplicit).toBool());
  ui_->checkbox_warncloseplaylist->setChecked(s.value(kWarnClosePlaylist, kDefaultWarnClosePlaylist).toBool());
  ui_->checkbox_continueonerror->setChecked(s.value(kContinueOnError, kDefaultContinueOnError).toBool());
  ui_->checkbox_greyout_songs_startup->setChecked(s.value(kGreyoutSongsStartup, kDefaultGreyoutSongsStartup).toBool());
  ui_->checkbox_greyout_songs_play->setChecked(s.value(kGreyoutSongsPlay, kDefaultGreyoutSongsPlay).toBool());
  ui_->checkbox_select_track->setChecked(s.value(kSelectTrack, kDefaultSelectTrack).toBool());
  ui_->checkbox_show_toolbar->setChecked(s.value(kShowToolbar, kDefaultShowToolbar).toBool());
  ui_->checkbox_playlist_clear->setChecked(s.value(kPlaylistClear, kDefaultPlaylistClear).toBool());
  ui_->checkbox_auto_sort->setChecked(s.value(kAutoSort, kDefaultAutoSort).toBool());

  LoadPathType(s);

  ui_->checkbox_editmetadatainline->setChecked(s.value(kEditMetadataInline, kDefaultEditMetadataInline).toBool());
  ui_->checkbox_writemetadata->setChecked(s.value(kWriteMetadata, kDefaultWriteMetadata).toBool());

  ui_->checkbox_delete_files->setChecked(s.value(kDeleteFiles, kDefaultDeleteFiles).toBool());

  ui_->spinbox_scan_half_playing_time_s->setValue(s.value(kScanHalfPlayingTimeS, kDefaultScanHalfPlayingTimeS).toInt());
  ui_->spinbox_scan_percent_interest_song->setValue(s.value(kScanPercentInterestSong, kDefaultScanPercentInterestSong).toInt());

  s.endGroup();

  Init(ui_->layout_playlistsettingspage->parentWidget());

  if (!Settings().childGroups().contains(QLatin1String(kSettingsGroup))) set_changed();

}

void PlaylistSettingsPage::LoadPathType(const Settings &s) {

  const PathType path_type = static_cast<PathType>(s.value(kPathType, static_cast<int>(kDefaultPathType)).toInt());
  switch (path_type) {
    case PathType::Automatic:
      ui_->radiobutton_automaticpath->setChecked(true);
      break;
    case PathType::Absolute:
      ui_->radiobutton_absolutepath->setChecked(true);
      break;
    case PathType::Relative:
      ui_->radiobutton_relativepath->setChecked(true);
      break;
    case PathType::Ask_User:
      ui_->radiobutton_askpath->setChecked(true);
  }

}

// The path type can also be changed when saving a playlist while the settings dialog is open, so it's only saved when it was changed on the page, see SaveSharedCheckBox().
void PlaylistSettingsPage::Save() {

  PathType path_type = PathType::Automatic;
  if (ui_->radiobutton_automaticpath->isChecked()) {
    path_type = PathType::Automatic;
  }
  else if (ui_->radiobutton_absolutepath->isChecked()) {
    path_type = PathType::Absolute;
  }
  else if (ui_->radiobutton_relativepath->isChecked()) {
    path_type = PathType::Relative;
  }
  else if (ui_->radiobutton_askpath->isChecked()) {
    path_type = PathType::Ask_User;
  }
  const bool path_type_changed = IsWidgetChanged(ui_->radiobutton_automaticpath) || IsWidgetChanged(ui_->radiobutton_absolutepath) || IsWidgetChanged(ui_->radiobutton_relativepath) || IsWidgetChanged(ui_->radiobutton_askpath);

  Settings s;
  s.beginGroup(kSettingsGroup);
  s.setValue(kAlternatingRowColors, ui_->checkbox_alternating_row_colors->isChecked());
  s.setValue(kShowBars, ui_->checkbox_barscurrenttrack->isChecked());
  s.setValue(kGlowEffect, ui_->checkbox_glowcurrenttrack->isChecked());
  s.setValue(kShowExplicit, ui_->checkbox_show_explicit->isChecked());
  SaveSharedCheckBox(s, QLatin1String(kWarnClosePlaylist), ui_->checkbox_warncloseplaylist);
  s.setValue(kContinueOnError, ui_->checkbox_continueonerror->isChecked());
  s.setValue(kGreyoutSongsStartup, ui_->checkbox_greyout_songs_startup->isChecked());
  s.setValue(kGreyoutSongsPlay, ui_->checkbox_greyout_songs_play->isChecked());
  s.setValue(kSelectTrack, ui_->checkbox_select_track->isChecked());
  s.setValue(kShowToolbar, ui_->checkbox_show_toolbar->isChecked());
  s.setValue(kPlaylistClear, ui_->checkbox_playlist_clear->isChecked());
  if (path_type_changed || !s.contains(kPathType)) {
    s.setValue(kPathType, static_cast<int>(path_type));
  }
  else {
    LoadPathType(s);
  }
  s.setValue(kEditMetadataInline, ui_->checkbox_editmetadatainline->isChecked());
  s.setValue(kWriteMetadata, ui_->checkbox_writemetadata->isChecked());
  s.setValue(kDeleteFiles, ui_->checkbox_delete_files->isChecked());
  s.setValue(kAutoSort, ui_->checkbox_auto_sort->isChecked());
  s.setValue(kScanHalfPlayingTimeS, ui_->spinbox_scan_half_playing_time_s->value());
  s.setValue(kScanPercentInterestSong, ui_->spinbox_scan_percent_interest_song->value());
  s.endGroup();

}
