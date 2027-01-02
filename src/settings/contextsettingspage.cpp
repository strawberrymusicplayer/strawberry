/*
 * Strawberry Music Player
 * This code was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2018-2027, Jonas Kvinge <jonas@jkvinge.net>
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
#include <QAction>
#include <QIODevice>
#include <QFile>
#include <QFont>
#include <QColorDialog>
#include <QPalette>
#include <QPushButton>
#include <QMenu>
#include <QCursor>
#include <QCheckBox>
#include <QToolButton>
#include <QToolTip>
#include <QLineEdit>
#include <QTextEdit>
#include <QFontComboBox>

#include "constants/mainwindowsettings.h"
#include "constants/contextsettings.h"
#include "core/logging.h"
#include "core/iconloader.h"
#include "settings.h"
#include "settingspage.h"
#include "settingsdialog.h"
#include "contextsettingspage.h"
#include "ui_contextsettingspage.h"

using namespace Qt::Literals::StringLiterals;
using namespace ContextSettings;

ContextSettingsPage::ContextSettingsPage(SettingsDialog *dialog, QWidget *parent)
    : SettingsPage(dialog, parent),
      ui_(new Ui_ContextSettingsPage) {

  ui_->setupUi(this);
  setWindowIcon(IconLoader::Load(u"view-choose"_s, true, 0, 32));

  QObject::connect(ui_->select_synced_lyrics_color, &QPushButton::clicked, this, &ContextSettingsPage::SelectSyncedLyricsColor);
  QObject::connect(ui_->checkbox_synced_lyrics_system_color, &QCheckBox::toggled, this, &ContextSettingsPage::UpdateSyncedLyricsColor);
  QObject::connect(ui_->checkbox_synced_lyrics_bold, &QCheckBox::toggled, this, &ContextSettingsPage::UpdateSyncedLyricsNotHighlighted);
  QObject::connect(ui_->checkbox_synced_lyrics_italic, &QCheckBox::toggled, this, &ContextSettingsPage::UpdateSyncedLyricsNotHighlighted);
  QObject::connect(ui_->checkbox_synced_lyrics_system_color, &QCheckBox::toggled, this, &ContextSettingsPage::UpdateSyncedLyricsNotHighlighted);

  // Create and populate the helper menus
  QMenu *menu = new QMenu(this);
  menu->addAction(ui_->action_title);
  menu->addAction(ui_->action_titlesort);
  menu->addAction(ui_->action_album);
  menu->addAction(ui_->action_albumsort);
  menu->addAction(ui_->action_artist);
  menu->addAction(ui_->action_artistsort);
  menu->addAction(ui_->action_albumartist);
  menu->addAction(ui_->action_albumartistsort);
  menu->addAction(ui_->action_track);
  menu->addAction(ui_->action_disc);
  menu->addAction(ui_->action_year);
  menu->addAction(ui_->action_originalyear);
  menu->addAction(ui_->action_composer);
  menu->addAction(ui_->action_composersort);
  menu->addAction(ui_->action_performer);
  menu->addAction(ui_->action_performersort);
  menu->addAction(ui_->action_grouping);
  menu->addAction(ui_->action_filename);
  menu->addAction(ui_->action_url);
  menu->addAction(ui_->action_length);
  menu->addAction(ui_->action_genre);
  menu->addAction(ui_->action_playcount);
  menu->addAction(ui_->action_skipcount);
  menu->addSeparator();
  menu->addAction(ui_->action_newline);
  ui_->context_exp_chooser1->setMenu(menu);
  ui_->context_exp_chooser2->setMenu(menu);
  ui_->context_exp_chooser1->setPopupMode(QToolButton::InstantPopup);
  ui_->context_exp_chooser2->setPopupMode(QToolButton::InstantPopup);
  // We need this because by default menus don't show tooltips
  QObject::connect(menu, &QMenu::hovered, this, &ContextSettingsPage::ShowMenuTooltip);

  QObject::connect(ui_->context_exp_chooser1, &QToolButton::triggered, this, &ContextSettingsPage::InsertVariableFirstLine);
  QObject::connect(ui_->context_exp_chooser2, &QToolButton::triggered, this, &ContextSettingsPage::InsertVariableSecondLine);

  // Icons
  ui_->context_exp_chooser1->setIcon(IconLoader::Load(u"list-add"_s));
  ui_->context_exp_chooser2->setIcon(IconLoader::Load(u"list-add"_s));

  // Synchronized lyrics are shown in place of the song lyrics, so the option only applies when song lyrics are shown.
  QObject::connect(ui_->checkbox_song_lyrics, &QCheckBox::toggled, ui_->checkbox_synced_lyrics, &QCheckBox::setEnabled);
  // The style of the currently playing lyrics only applies when synchronized lyrics are shown.
  QObject::connect(ui_->checkbox_song_lyrics, &QCheckBox::toggled, this, &ContextSettingsPage::UpdateSyncedLyricsStyleEnabled);
  QObject::connect(ui_->checkbox_synced_lyrics, &QCheckBox::toggled, this, &ContextSettingsPage::UpdateSyncedLyricsStyleEnabled);

  QObject::connect(ui_->font_headline, &QFontComboBox::currentFontChanged, this, &ContextSettingsPage::HeadlineFontChanged);
  QObject::connect(ui_->font_size_headline, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &ContextSettingsPage::HeadlineFontChanged);
  QObject::connect(ui_->font_normal, &QFontComboBox::currentFontChanged, this, &ContextSettingsPage::NormalFontChanged);
  QObject::connect(ui_->font_size_normal, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &ContextSettingsPage::NormalFontChanged);

  QFile file(u":/text/ghosts.txt"_s);
  if (file.open(QIODevice::ReadOnly)) {
    QString text = QString::fromUtf8(file.readAll());
    ui_->preview_headline->setText(text);
    ui_->preview_normal->setText(text);
    file.close();
  }
  else {
    qLog(Error) << "Could not open" << file.fileName() << "for reading:" << file.errorString();
  }

}

ContextSettingsPage::~ContextSettingsPage() { delete ui_; }

void ContextSettingsPage::Load() {

  Settings s;
  s.beginGroup(kSettingsGroup);

  ui_->context_custom_text1->setText(s.value(kSettingsTitleFmt, QLatin1String(kDefaultTitleFmt)).toString());
  ui_->context_custom_text2->setText(s.value(kSettingsSummaryFmt, QLatin1String(kDefaultSummaryFmt)).toString());

  ui_->checkbox_album->setChecked(s.value(kAlbum, kDefaultAlbum).toBool());
  ui_->checkbox_technical_data->setChecked(s.value(kTechnicalData, kDefaultTechnicalData).toBool());
  ui_->checkbox_song_lyrics->setChecked(s.value(kSongLyrics, kDefaultSongLyrics).toBool());
  ui_->checkbox_synced_lyrics->setChecked(s.value(kSyncedLyrics, kDefaultSyncedLyrics).toBool());
  ui_->checkbox_synced_lyrics_click_to_seek->setChecked(s.value(kSyncedLyricsClickToSeek, kDefaultSyncedLyricsClickToSeek).toBool());
  ui_->checkbox_search_lyrics->setChecked(s.value(kSearchLyrics, kDefaultSearchLyrics).toBool());
  ui_->checkbox_synced_lyrics_bold->setChecked(s.value(kSyncedLyricsBold, kDefaultSyncedLyricsBold).toBool());
  ui_->checkbox_synced_lyrics_italic->setChecked(s.value(kSyncedLyricsItalic, kDefaultSyncedLyricsItalic).toBool());
  ui_->checkbox_synced_lyrics_system_color->setChecked(s.value(kSyncedLyricsSystemColor, kDefaultSyncedLyricsSystemColor).toBool());
  ui_->checkbox_synced_lyrics->setEnabled(ui_->checkbox_song_lyrics->isChecked());

  // Invalid when no color was chosen, then the system text color is shown, and no color is saved, so it follows the theme.
  synced_lyrics_color_ = s.value(kSyncedLyricsColor).value<QColor>();
  UpdateSyncedLyricsColor();
  UpdateSyncedLyricsNotHighlighted();
  UpdateSyncedLyricsStyleEnabled();

  // Fonts
  QString default_font;
  int i = ui_->font_headline->findText(QLatin1String(kDefaultFontFamily));
  if (i >= 0) {
    default_font = QLatin1String(kDefaultFontFamily);
  }
  else {
    default_font = font().family();
  }
  ui_->font_headline->setCurrentFont(s.value(kFontHeadline, default_font).toString());
  ui_->font_normal->setCurrentFont(s.value(kFontNormal, default_font).toString());
  ui_->font_size_headline->setValue(s.value(kFontSizeHeadline, kDefaultFontSizeHeadline).toReal());
  ui_->font_size_normal->setValue(s.value(kFontSizeNormal, font().pointSizeF()).toReal());

  s.endGroup();

  s.beginGroup(MainWindowSettings::kSettingsGroup);
  ui_->checkbox_search_cover->setChecked(s.value(MainWindowSettings::kSearchForCoverAuto, MainWindowSettings::kDefaultSearchForCoverAuto).toBool());
  s.endGroup();

  Init(ui_->layout_contextsettingspage->parentWidget());

  if (!Settings().childGroups().contains(QLatin1String(kSettingsGroup))) set_changed();

}

void ContextSettingsPage::Save() {

  Settings s;

  s.beginGroup(kSettingsGroup);
  s.setValue(kSettingsTitleFmt, ui_->context_custom_text1->text());
  s.setValue(kSettingsSummaryFmt, ui_->context_custom_text2->text());
  s.setValue(kAlbum, ui_->checkbox_album->isChecked());
  s.setValue(kTechnicalData, ui_->checkbox_technical_data->isChecked());
  s.setValue(kSongLyrics, ui_->checkbox_song_lyrics->isChecked());
  s.setValue(kSyncedLyrics, ui_->checkbox_synced_lyrics->isChecked());
  s.setValue(kSyncedLyricsClickToSeek, ui_->checkbox_synced_lyrics_click_to_seek->isChecked());
  s.setValue(kSearchCover, ui_->checkbox_search_cover->isChecked());
  s.setValue(kSearchLyrics, ui_->checkbox_search_lyrics->isChecked());
  s.setValue(kSyncedLyricsBold, ui_->checkbox_synced_lyrics_bold->isChecked());
  s.setValue(kSyncedLyricsItalic, ui_->checkbox_synced_lyrics_italic->isChecked());
  s.setValue(kSyncedLyricsSystemColor, ui_->checkbox_synced_lyrics_system_color->isChecked());
  s.setValue(kFontHeadline, ui_->font_headline->currentFont().family());
  s.setValue(kFontNormal, ui_->font_normal->currentFont().family());
  s.setValue(kFontSizeHeadline, ui_->font_size_headline->value());
  s.setValue(kFontSizeNormal, ui_->font_size_normal->value());
  // Only a chosen color is saved, not the system text color at the time.
  if (synced_lyrics_color_.isValid()) {
    s.setValue(kSyncedLyricsColor, synced_lyrics_color_);
  }
  s.endGroup();

  s.beginGroup(MainWindowSettings::kSettingsGroup);
  s.setValue(MainWindowSettings::kSearchForCoverAuto, ui_->checkbox_search_cover->isChecked());
  s.endGroup();

}

void ContextSettingsPage::InsertVariableFirstLine(QAction *action) {
  // We use action name, therefore those shouldn't be translatable
  ui_->context_custom_text1->insert(action->text());
}

void ContextSettingsPage::InsertVariableSecondLine(QAction *action) {
  // We use action name, therefore those shouldn't be translatable
  ui_->context_custom_text2->insert(action->text());
}

void ContextSettingsPage::ShowMenuTooltip(QAction *action) {
  QToolTip::showText(QCursor::pos(), action->toolTip());
}

void ContextSettingsPage::HeadlineFontChanged() {

  QFont font(ui_->font_headline->currentFont());
  if (ui_->font_size_headline->value() > 0) {
    font.setPointSizeF(ui_->font_size_headline->value());
  }
  ui_->preview_headline->setFont(font);

}

void ContextSettingsPage::NormalFontChanged() {

  QFont font(ui_->font_normal->currentFont());
  if (ui_->font_size_normal->value() > 0) {
    font.setPointSizeF(ui_->font_size_normal->value());
  }
  ui_->preview_normal->setFont(font);

}

void ContextSettingsPage::SelectSyncedLyricsColor() {

  const QColor color = QColorDialog::getColor(synced_lyrics_color_.isValid() ? synced_lyrics_color_ : palette().color(QPalette::Text), this);
  if (!color.isValid()) return;
  synced_lyrics_color_ = color;
  UpdateSyncedLyricsColor();
  UpdateSyncedLyricsNotHighlighted();
  set_changed();

}

void ContextSettingsPage::UpdateSyncedLyricsColor() {

  const bool system_color = ui_->checkbox_synced_lyrics_system_color->isChecked();
  ui_->select_synced_lyrics_color->setEnabled(!system_color);
  ui_->label_synced_lyrics_color->setEnabled(!system_color);
  const QColor color = system_color || !synced_lyrics_color_.isValid() ? palette().color(QPalette::Text) : synced_lyrics_color_;
  ui_->select_synced_lyrics_color->setStyleSheet(QStringLiteral("background-color: rgb(%1, %2, %3); border: 1px dotted black;").arg(color.red()).arg(color.green()).arg(color.blue()));

}

void ContextSettingsPage::UpdateSyncedLyricsNotHighlighted() {

  // Without bold, italic or a chosen color, the currently playing line looks like the other lines.
  const bool system_color = ui_->checkbox_synced_lyrics_system_color->isChecked() || !synced_lyrics_color_.isValid();
  const bool not_highlighted = !ui_->checkbox_synced_lyrics_bold->isChecked() && !ui_->checkbox_synced_lyrics_italic->isChecked() && system_color;
  ui_->label_synced_lyrics_not_highlighted->setVisible(not_highlighted);

}

void ContextSettingsPage::UpdateSyncedLyricsStyleEnabled() {

  ui_->groupbox_synced_lyrics_style->setEnabled(ui_->checkbox_song_lyrics->isChecked() && ui_->checkbox_synced_lyrics->isChecked());
  ui_->checkbox_synced_lyrics_click_to_seek->setEnabled(ui_->checkbox_song_lyrics->isChecked() && ui_->checkbox_synced_lyrics->isChecked());

}
