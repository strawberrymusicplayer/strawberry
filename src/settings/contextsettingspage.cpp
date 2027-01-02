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
#include <QDoubleSpinBox>
#include <QLabel>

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

  synced_lyrics_style_ = LyricsStyle{ui_->checkbox_synced_lyrics_custom_font, ui_->label_synced_lyrics_font, ui_->font_synced_lyrics, ui_->label_synced_lyrics_font_size, ui_->font_size_synced_lyrics, ui_->checkbox_synced_lyrics_bold, ui_->checkbox_synced_lyrics_italic, ui_->checkbox_synced_lyrics_underline, ui_->checkbox_synced_lyrics_system_color, ui_->label_synced_lyrics_color, ui_->select_synced_lyrics_color, ui_->preview_synced_lyrics, kSyncedLyricsFont, kSyncedLyricsFontSize, kSyncedLyricsColor, QColor()};
  translated_lyrics_style_ = LyricsStyle{ui_->checkbox_translated_lyrics_custom_font, ui_->label_translated_lyrics_font, ui_->font_translated_lyrics, ui_->label_translated_lyrics_font_size, ui_->font_size_translated_lyrics, ui_->checkbox_translated_lyrics_bold, ui_->checkbox_translated_lyrics_italic, ui_->checkbox_translated_lyrics_underline, ui_->checkbox_translated_lyrics_system_color, ui_->label_translated_lyrics_color, ui_->select_translated_lyrics_color, ui_->preview_translated_lyrics, kTranslatedLyricsFont, kTranslatedLyricsFontSize, kTranslatedLyricsColor, QColor()};
  current_translated_lyrics_style_ = LyricsStyle{ui_->checkbox_current_translated_lyrics_custom_font, ui_->label_current_translated_lyrics_font, ui_->font_current_translated_lyrics, ui_->label_current_translated_lyrics_font_size, ui_->font_size_current_translated_lyrics, ui_->checkbox_current_translated_lyrics_bold, ui_->checkbox_current_translated_lyrics_italic, ui_->checkbox_current_translated_lyrics_underline, ui_->checkbox_current_translated_lyrics_system_color, ui_->label_current_translated_lyrics_color, ui_->select_current_translated_lyrics_color, ui_->preview_current_translated_lyrics, kCurrentTranslatedLyricsFont, kCurrentTranslatedLyricsFontSize, kCurrentTranslatedLyricsColor, QColor()};

  QObject::connect(ui_->select_synced_lyrics_color, &QPushButton::clicked, this, [this]() { SelectLyricsColor(synced_lyrics_style_); });
  QObject::connect(ui_->select_translated_lyrics_color, &QPushButton::clicked, this, [this]() { SelectLyricsColor(translated_lyrics_style_); });
  QObject::connect(ui_->select_current_translated_lyrics_color, &QPushButton::clicked, this, [this]() { SelectLyricsColor(current_translated_lyrics_style_); });

  for (QCheckBox *checkbox : {ui_->checkbox_synced_lyrics_custom_font, ui_->checkbox_synced_lyrics_bold, ui_->checkbox_synced_lyrics_italic, ui_->checkbox_synced_lyrics_underline, ui_->checkbox_synced_lyrics_album_cover_color, ui_->checkbox_synced_lyrics_system_color}) {
    QObject::connect(checkbox, &QCheckBox::toggled, this, &ContextSettingsPage::UpdateSyncedLyricsStyle);
  }
  for (QCheckBox *checkbox : {ui_->checkbox_translated_lyrics_custom_font, ui_->checkbox_translated_lyrics_bold, ui_->checkbox_translated_lyrics_italic, ui_->checkbox_translated_lyrics_underline, ui_->checkbox_translated_lyrics_system_color}) {
    QObject::connect(checkbox, &QCheckBox::toggled, this, &ContextSettingsPage::UpdateTranslatedLyricsStyle);
  }
  for (QCheckBox *checkbox : {ui_->checkbox_current_translated_lyrics_custom_font, ui_->checkbox_current_translated_lyrics_bold, ui_->checkbox_current_translated_lyrics_italic, ui_->checkbox_current_translated_lyrics_underline, ui_->checkbox_current_translated_lyrics_system_color}) {
    QObject::connect(checkbox, &QCheckBox::toggled, this, &ContextSettingsPage::UpdateCurrentTranslatedLyricsStyle);
  }
  QObject::connect(ui_->checkbox_current_translated_lyrics_custom_style, &QCheckBox::toggled, ui_->widget_current_translated_lyrics_custom_style, &QWidget::setVisible);
  // The font of the lyrics is used without a different font.
  for (QFontComboBox *font : {ui_->font_normal, ui_->font_synced_lyrics, ui_->font_translated_lyrics, ui_->font_current_translated_lyrics}) {
    QObject::connect(font, &QFontComboBox::currentFontChanged, this, &ContextSettingsPage::UpdateSyncedLyricsStyle);
    QObject::connect(font, &QFontComboBox::currentFontChanged, this, &ContextSettingsPage::UpdateTranslatedLyricsStyle);
    QObject::connect(font, &QFontComboBox::currentFontChanged, this, &ContextSettingsPage::UpdateCurrentTranslatedLyricsStyle);
  }
  for (QDoubleSpinBox *font_size : {ui_->font_size_normal, ui_->font_size_synced_lyrics, ui_->font_size_translated_lyrics, ui_->font_size_current_translated_lyrics}) {
    QObject::connect(font_size, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &ContextSettingsPage::UpdateSyncedLyricsStyle);
    QObject::connect(font_size, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &ContextSettingsPage::UpdateTranslatedLyricsStyle);
    QObject::connect(font_size, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &ContextSettingsPage::UpdateCurrentTranslatedLyricsStyle);
  }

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
  ui_->checkbox_synced_lyrics_scroll->setChecked(s.value(kSyncedLyricsScroll, kDefaultSyncedLyricsScroll).toBool());
  ui_->checkbox_search_lyrics->setChecked(s.value(kSearchLyrics, kDefaultSearchLyrics).toBool());
  ui_->checkbox_synced_lyrics_bold->setChecked(s.value(kSyncedLyricsBold, kDefaultSyncedLyricsBold).toBool());
  ui_->checkbox_synced_lyrics_italic->setChecked(s.value(kSyncedLyricsItalic, kDefaultSyncedLyricsItalic).toBool());
  ui_->checkbox_synced_lyrics_underline->setChecked(s.value(kSyncedLyricsUnderline, kDefaultSyncedLyricsUnderline).toBool());
  ui_->checkbox_synced_lyrics_system_color->setChecked(s.value(kSyncedLyricsSystemColor, kDefaultSyncedLyricsSystemColor).toBool());
  ui_->checkbox_synced_lyrics_album_cover_color->setChecked(s.value(kSyncedLyricsAlbumCoverColor, kDefaultSyncedLyricsAlbumCoverColor).toBool());
  ui_->checkbox_synced_lyrics_custom_font->setChecked(s.value(kSyncedLyricsCustomFont, kDefaultSyncedLyricsCustomFont).toBool());
  ui_->checkbox_translated_lyrics_bold->setChecked(s.value(kTranslatedLyricsBold, kDefaultTranslatedLyricsBold).toBool());
  ui_->checkbox_translated_lyrics_italic->setChecked(s.value(kTranslatedLyricsItalic, kDefaultTranslatedLyricsItalic).toBool());
  ui_->checkbox_translated_lyrics_underline->setChecked(s.value(kTranslatedLyricsUnderline, kDefaultTranslatedLyricsUnderline).toBool());
  ui_->checkbox_translated_lyrics_custom_font->setChecked(s.value(kTranslatedLyricsCustomFont, kDefaultTranslatedLyricsCustomFont).toBool());
  ui_->checkbox_translated_lyrics_system_color->setChecked(s.value(kTranslatedLyricsSystemColor, kDefaultTranslatedLyricsSystemColor).toBool());
  ui_->checkbox_translated_lyrics_album_cover_color->setChecked(s.value(kTranslatedLyricsAlbumCoverColor, kDefaultTranslatedLyricsAlbumCoverColor).toBool());
  ui_->checkbox_synced_lyrics->setEnabled(ui_->checkbox_song_lyrics->isChecked());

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

  // These use the normal font as the default, so it needs to be loaded first.
  LoadLyricsStyle(s, synced_lyrics_style_);
  LoadLyricsStyle(s, translated_lyrics_style_);

  // Until a different style was saved, it starts with the style of the other translated lines, but bold.
  const bool custom_style = s.value(kCurrentTranslatedLyricsCustomStyle, kDefaultCurrentTranslatedLyricsCustomStyle).toBool();
  ui_->checkbox_current_translated_lyrics_custom_style->setChecked(custom_style);
  ui_->widget_current_translated_lyrics_custom_style->setVisible(custom_style);
  ui_->checkbox_current_translated_lyrics_custom_font->setChecked(s.value(kCurrentTranslatedLyricsCustomFont, ui_->checkbox_translated_lyrics_custom_font->isChecked()).toBool());
  ui_->checkbox_current_translated_lyrics_bold->setChecked(s.value(kCurrentTranslatedLyricsBold, kDefaultCurrentTranslatedLyricsBold).toBool());
  ui_->checkbox_current_translated_lyrics_italic->setChecked(s.value(kCurrentTranslatedLyricsItalic, ui_->checkbox_translated_lyrics_italic->isChecked()).toBool());
  ui_->checkbox_current_translated_lyrics_underline->setChecked(s.value(kCurrentTranslatedLyricsUnderline, ui_->checkbox_translated_lyrics_underline->isChecked()).toBool());
  ui_->checkbox_current_translated_lyrics_album_cover_color->setChecked(s.value(kCurrentTranslatedLyricsAlbumCoverColor, ui_->checkbox_translated_lyrics_album_cover_color->isChecked()).toBool());
  ui_->checkbox_current_translated_lyrics_system_color->setChecked(s.value(kCurrentTranslatedLyricsSystemColor, ui_->checkbox_translated_lyrics_system_color->isChecked()).toBool());
  ui_->font_current_translated_lyrics->setCurrentFont(s.value(kCurrentTranslatedLyricsFont, ui_->font_translated_lyrics->currentFont().family()).toString());
  ui_->font_size_current_translated_lyrics->setValue(s.value(kCurrentTranslatedLyricsFontSize, ui_->font_size_translated_lyrics->value()).toReal());
  current_translated_lyrics_style_.color = s.value(kCurrentTranslatedLyricsColor, translated_lyrics_style_.color).value<QColor>();

  UpdateSyncedLyricsStyle();
  UpdateTranslatedLyricsStyle();
  UpdateCurrentTranslatedLyricsStyle();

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
  SaveSharedCheckBox(s, QLatin1String(kAlbum), ui_->checkbox_album);
  SaveSharedCheckBox(s, QLatin1String(kTechnicalData), ui_->checkbox_technical_data);
  SaveSharedCheckBox(s, QLatin1String(kSongLyrics), ui_->checkbox_song_lyrics);
  s.setValue(kSyncedLyrics, ui_->checkbox_synced_lyrics->isChecked());
  s.setValue(kSyncedLyricsClickToSeek, ui_->checkbox_synced_lyrics_click_to_seek->isChecked());
  s.setValue(kSyncedLyricsScroll, ui_->checkbox_synced_lyrics_scroll->isChecked());
  SaveSharedCheckBox(s, QLatin1String(kSearchLyrics), ui_->checkbox_search_lyrics);
  s.setValue(kSyncedLyricsBold, ui_->checkbox_synced_lyrics_bold->isChecked());
  s.setValue(kSyncedLyricsItalic, ui_->checkbox_synced_lyrics_italic->isChecked());
  s.setValue(kSyncedLyricsUnderline, ui_->checkbox_synced_lyrics_underline->isChecked());
  s.setValue(kSyncedLyricsSystemColor, ui_->checkbox_synced_lyrics_system_color->isChecked());
  s.setValue(kSyncedLyricsAlbumCoverColor, ui_->checkbox_synced_lyrics_album_cover_color->isChecked());
  s.setValue(kSyncedLyricsCustomFont, ui_->checkbox_synced_lyrics_custom_font->isChecked());
  s.setValue(kTranslatedLyricsBold, ui_->checkbox_translated_lyrics_bold->isChecked());
  s.setValue(kTranslatedLyricsItalic, ui_->checkbox_translated_lyrics_italic->isChecked());
  s.setValue(kTranslatedLyricsUnderline, ui_->checkbox_translated_lyrics_underline->isChecked());
  s.setValue(kTranslatedLyricsCustomFont, ui_->checkbox_translated_lyrics_custom_font->isChecked());
  s.setValue(kTranslatedLyricsSystemColor, ui_->checkbox_translated_lyrics_system_color->isChecked());
  s.setValue(kTranslatedLyricsAlbumCoverColor, ui_->checkbox_translated_lyrics_album_cover_color->isChecked());
  s.setValue(kFontHeadline, ui_->font_headline->currentFont().family());
  s.setValue(kFontNormal, ui_->font_normal->currentFont().family());
  s.setValue(kFontSizeHeadline, ui_->font_size_headline->value());
  s.setValue(kFontSizeNormal, ui_->font_size_normal->value());
  SaveLyricsStyle(s, synced_lyrics_style_);
  SaveLyricsStyle(s, translated_lyrics_style_);
  s.setValue(kCurrentTranslatedLyricsCustomStyle, ui_->checkbox_current_translated_lyrics_custom_style->isChecked());
  if (ui_->checkbox_current_translated_lyrics_custom_style->isChecked()) {
    s.setValue(kCurrentTranslatedLyricsCustomFont, ui_->checkbox_current_translated_lyrics_custom_font->isChecked());
    s.setValue(kCurrentTranslatedLyricsBold, ui_->checkbox_current_translated_lyrics_bold->isChecked());
    s.setValue(kCurrentTranslatedLyricsItalic, ui_->checkbox_current_translated_lyrics_italic->isChecked());
    s.setValue(kCurrentTranslatedLyricsUnderline, ui_->checkbox_current_translated_lyrics_underline->isChecked());
    s.setValue(kCurrentTranslatedLyricsAlbumCoverColor, ui_->checkbox_current_translated_lyrics_album_cover_color->isChecked());
    s.setValue(kCurrentTranslatedLyricsSystemColor, ui_->checkbox_current_translated_lyrics_system_color->isChecked());
    SaveLyricsStyle(s, current_translated_lyrics_style_);
  }
  s.endGroup();

  s.beginGroup(MainWindowSettings::kSettingsGroup);
  SaveSharedCheckBox(s, QLatin1String(MainWindowSettings::kSearchForCoverAuto), ui_->checkbox_search_cover);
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

void ContextSettingsPage::LoadLyricsStyle(const Settings &s, LyricsStyle &style) {

  style.font->setCurrentFont(s.value(style.font_key, ui_->font_normal->currentFont().family()).toString());
  style.font_size->setValue(s.value(style.font_size_key, ui_->font_size_normal->value()).toReal());
  style.color = s.value(style.color_key).value<QColor>();

}

void ContextSettingsPage::SaveLyricsStyle(Settings &s, const LyricsStyle &style) {

  // Only a chosen font is saved, otherwise the font for the lyrics is still the default if that is changed.
  if (style.checkbox_custom_font->isChecked()) {
    s.setValue(style.font_key, style.font->currentFont().family());
    s.setValue(style.font_size_key, style.font_size->value());
  }
  // Only a chosen color is saved, not the system text color at the time.
  if (style.color.isValid()) {
    s.setValue(style.color_key, style.color);
  }

}

void ContextSettingsPage::SelectLyricsColor(LyricsStyle &style) {

  const QColor color = QColorDialog::getColor(style.color.isValid() ? style.color : palette().color(QPalette::Text), this);
  if (!color.isValid()) return;
  style.color = color;
  UpdateSyncedLyricsStyle();
  UpdateTranslatedLyricsStyle();
  UpdateCurrentTranslatedLyricsStyle();
  set_changed();

}

void ContextSettingsPage::UpdateLyricsStyle(const LyricsStyle &style) {

  const bool custom_font = style.checkbox_custom_font->isChecked();
  style.label_font->setEnabled(custom_font);
  style.font->setEnabled(custom_font);
  style.label_font_size->setEnabled(custom_font);
  style.font_size->setEnabled(custom_font);

  const bool system_color = style.checkbox_system_color->isChecked();
  style.select_color->setEnabled(!system_color);
  style.label_color->setEnabled(!system_color);
  const QColor color = system_color || !style.color.isValid() ? palette().color(QPalette::Text) : style.color;
  style.select_color->setStyleSheet(QStringLiteral("background-color: rgb(%1, %2, %3); border: 1px dotted black;").arg(color.red()).arg(color.green()).arg(color.blue()));

  QFont font(custom_font ? style.font->currentFont() : ui_->font_normal->currentFont());
  const qreal font_size = custom_font ? style.font_size->value() : ui_->font_size_normal->value();
  if (font_size > 0) font.setPointSizeF(font_size);
  font.setBold(style.checkbox_bold->isChecked());
  font.setItalic(style.checkbox_italic->isChecked());
  font.setUnderline(style.checkbox_underline->isChecked());
  style.preview->setFont(font);
  QPalette preview_palette = palette();
  // The lyrics have the text color, not the color of the text of a label.
  preview_palette.setColor(QPalette::WindowText, color);
  style.preview->setPalette(preview_palette);

}

void ContextSettingsPage::UpdateSyncedLyricsStyle() {

  UpdateLyricsStyle(synced_lyrics_style_);
  UpdateSyncedLyricsNotHighlighted();

}

void ContextSettingsPage::UpdateTranslatedLyricsStyle() {

  UpdateLyricsStyle(translated_lyrics_style_);

}

void ContextSettingsPage::UpdateCurrentTranslatedLyricsStyle() {

  UpdateLyricsStyle(current_translated_lyrics_style_);

}

void ContextSettingsPage::UpdateSyncedLyricsNotHighlighted() {

  // Without a different font, bold, italic, underline or a chosen color, the currently playing line looks like the other lines.
  const bool system_color = !ui_->checkbox_synced_lyrics_album_cover_color->isChecked() && (ui_->checkbox_synced_lyrics_system_color->isChecked() || !synced_lyrics_style_.color.isValid());
  const bool same_font = !ui_->checkbox_synced_lyrics_custom_font->isChecked() || (ui_->font_synced_lyrics->currentFont().family() == ui_->font_normal->currentFont().family() && qFuzzyCompare(ui_->font_size_synced_lyrics->value(), ui_->font_size_normal->value()));
  const bool not_highlighted = same_font && !ui_->checkbox_synced_lyrics_bold->isChecked() && !ui_->checkbox_synced_lyrics_italic->isChecked() && !ui_->checkbox_synced_lyrics_underline->isChecked() && system_color;
  ui_->label_synced_lyrics_not_highlighted->setVisible(not_highlighted);

}

void ContextSettingsPage::UpdateSyncedLyricsStyleEnabled() {

  ui_->groupbox_translated_lyrics_style->setEnabled(ui_->checkbox_song_lyrics->isChecked());
  ui_->groupbox_synced_lyrics_style->setEnabled(ui_->checkbox_song_lyrics->isChecked() && ui_->checkbox_synced_lyrics->isChecked());
  ui_->checkbox_synced_lyrics_click_to_seek->setEnabled(ui_->checkbox_song_lyrics->isChecked() && ui_->checkbox_synced_lyrics->isChecked());
  ui_->checkbox_synced_lyrics_scroll->setEnabled(ui_->checkbox_song_lyrics->isChecked() && ui_->checkbox_synced_lyrics->isChecked());
  ui_->groupbox_current_translated_lyrics_style->setEnabled(ui_->checkbox_song_lyrics->isChecked() && ui_->checkbox_synced_lyrics->isChecked());

}
