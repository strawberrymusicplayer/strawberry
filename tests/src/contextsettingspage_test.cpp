/*
 * Strawberry Music Player
 * Copyright 2026-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include "gtest_include.h"

#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QCheckBox>

#include "settings/settings.h"
#include "constants/contextsettings.h"
#include "constants/mainwindowsettings.h"
#include "settings/contextsettingspage.h"

using namespace Qt::Literals::StringLiterals;

namespace {

class ContextSettingsPageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Settings s;
    s.remove(QLatin1String(ContextSettings::kSettingsGroup));
    s.remove(QLatin1String(MainWindowSettings::kSettingsGroup));
  }

  void TearDown() override {
    Settings s;
    s.remove(QLatin1String(ContextSettings::kSettingsGroup));
    s.remove(QLatin1String(MainWindowSettings::kSettingsGroup));
  }

  static QVariant SavedClickToSeek() {
    Settings s;
    s.beginGroup(ContextSettings::kSettingsGroup);
    return s.value(ContextSettings::kSyncedLyricsClickToSeek);
  }

  static QMap<QString, bool> DefaultCheckBoxStates() {
    return QMap<QString, bool>{
      {u"checkbox_album"_s, ContextSettings::kDefaultAlbum},
      {u"checkbox_technical_data"_s, ContextSettings::kDefaultTechnicalData},
      {u"checkbox_song_lyrics"_s, ContextSettings::kDefaultSongLyrics},
      {u"checkbox_synced_lyrics"_s, ContextSettings::kDefaultSyncedLyrics},
      {u"checkbox_synced_lyrics_click_to_seek"_s, ContextSettings::kDefaultSyncedLyricsClickToSeek},
      {u"checkbox_synced_lyrics_scroll"_s, ContextSettings::kDefaultSyncedLyricsScroll},
      {u"checkbox_search_cover"_s, MainWindowSettings::kDefaultSearchForCoverAuto},
      {u"checkbox_search_lyrics"_s, ContextSettings::kDefaultSearchLyrics},
      {u"checkbox_synced_lyrics_bold"_s, ContextSettings::kDefaultSyncedLyricsBold},
      {u"checkbox_synced_lyrics_italic"_s, ContextSettings::kDefaultSyncedLyricsItalic},
      {u"checkbox_synced_lyrics_underline"_s, ContextSettings::kDefaultSyncedLyricsUnderline},
      {u"checkbox_synced_lyrics_system_color"_s, ContextSettings::kDefaultSyncedLyricsSystemColor},
      {u"checkbox_synced_lyrics_album_cover_color"_s, ContextSettings::kDefaultSyncedLyricsAlbumCoverColor},
      {u"checkbox_synced_lyrics_custom_font"_s, ContextSettings::kDefaultSyncedLyricsCustomFont},
      {u"checkbox_translated_lyrics_bold"_s, ContextSettings::kDefaultTranslatedLyricsBold},
      {u"checkbox_translated_lyrics_italic"_s, ContextSettings::kDefaultTranslatedLyricsItalic},
      {u"checkbox_translated_lyrics_underline"_s, ContextSettings::kDefaultTranslatedLyricsUnderline},
      {u"checkbox_translated_lyrics_custom_font"_s, ContextSettings::kDefaultTranslatedLyricsCustomFont},
      {u"checkbox_translated_lyrics_system_color"_s, ContextSettings::kDefaultTranslatedLyricsSystemColor},
      {u"checkbox_translated_lyrics_album_cover_color"_s, ContextSettings::kDefaultTranslatedLyricsAlbumCoverColor},
      {u"checkbox_current_translated_lyrics_custom_style"_s, ContextSettings::kDefaultCurrentTranslatedLyricsCustomStyle},
      {u"checkbox_current_translated_lyrics_bold"_s, ContextSettings::kDefaultCurrentTranslatedLyricsBold},
      {u"checkbox_current_translated_lyrics_italic"_s, ContextSettings::kDefaultTranslatedLyricsItalic},
      {u"checkbox_current_translated_lyrics_underline"_s, ContextSettings::kDefaultTranslatedLyricsUnderline},
      {u"checkbox_current_translated_lyrics_custom_font"_s, ContextSettings::kDefaultTranslatedLyricsCustomFont},
      {u"checkbox_current_translated_lyrics_system_color"_s, ContextSettings::kDefaultTranslatedLyricsSystemColor},
      {u"checkbox_current_translated_lyrics_album_cover_color"_s, ContextSettings::kDefaultTranslatedLyricsAlbumCoverColor},
    };
  }

  static QMap<QString, bool> CheckBoxStates(const ContextSettingsPage &page) {
    QMap<QString, bool> states;
    const QList<QCheckBox*> checkboxes = page.findChildren<QCheckBox*>();
    for (const QCheckBox *checkbox : checkboxes) {
      states.insert(checkbox->objectName(), checkbox->isChecked());
    }
    return states;
  }

  static void ToggleCheckBoxes(const ContextSettingsPage &page) {
    const QList<QCheckBox*> checkboxes = page.findChildren<QCheckBox*>();
    for (QCheckBox *checkbox : checkboxes) {
      checkbox->toggle();
    }
  }

  static QCheckBox *CheckBox(ContextSettingsPage *page, const QString &name) { return page->findChild<QCheckBox*>(name); }
};

// Seeking by clicking a synchronized lyrics line is off by default, and saved when turned on.
TEST_F(ContextSettingsPageTest, ClickToSeekIsOffByDefaultAndSaved) {

  {
    ContextSettingsPage page(nullptr);
    page.Load();
    QCheckBox *checkbox_click_to_seek = CheckBox(&page, u"checkbox_synced_lyrics_click_to_seek"_s);
    ASSERT_NE(nullptr, checkbox_click_to_seek);
    EXPECT_FALSE(checkbox_click_to_seek->isChecked());
    EXPECT_EQ(ContextSettings::kDefaultSyncedLyricsClickToSeek, checkbox_click_to_seek->isChecked());
    checkbox_click_to_seek->setChecked(true);
    page.Save();
  }

  EXPECT_TRUE(SavedClickToSeek().toBool());

  ContextSettingsPage page(nullptr);
  page.Load();
  EXPECT_TRUE(CheckBox(&page, u"checkbox_synced_lyrics_click_to_seek"_s)->isChecked());

}

// The settings page is loaded again when the settings are opened after clicking Cancel, then changes which were not saved are gone.
TEST_F(ContextSettingsPageTest, CanceledChangesAreNotKept) {

  ContextSettingsPage page(nullptr);
  page.Load();
  const QStringList names = QStringList() << u"checkbox_synced_lyrics_album_cover_color"_s << u"checkbox_synced_lyrics_bold"_s;
  for (const QString &name : names) {
    QCheckBox *checkbox = CheckBox(&page, name);
    ASSERT_NE(nullptr, checkbox);
    const bool checked = checkbox->isChecked();
    checkbox->setChecked(!checked);
    page.Load();
    EXPECT_EQ(checked, checkbox->isChecked());
  }

}

// The option only applies when synchronized lyrics are shown.
TEST_F(ContextSettingsPageTest, ClickToSeekIsDisabledWithoutSyncedLyrics) {

  ContextSettingsPage page(nullptr);
  page.Load();
  QCheckBox *checkbox_song_lyrics = CheckBox(&page, u"checkbox_song_lyrics"_s);
  QCheckBox *checkbox_synced_lyrics = CheckBox(&page, u"checkbox_synced_lyrics"_s);
  QCheckBox *checkbox_click_to_seek = CheckBox(&page, u"checkbox_synced_lyrics_click_to_seek"_s);
  ASSERT_TRUE(checkbox_song_lyrics->isChecked());
  ASSERT_TRUE(checkbox_synced_lyrics->isChecked());
  EXPECT_TRUE(checkbox_click_to_seek->isEnabled());

  checkbox_synced_lyrics->setChecked(false);
  EXPECT_FALSE(checkbox_click_to_seek->isEnabled());

  checkbox_synced_lyrics->setChecked(true);
  checkbox_song_lyrics->setChecked(false);
  EXPECT_FALSE(checkbox_click_to_seek->isEnabled());

}

// Regression test: the default of a check box was its current state, so options which were not saved yet kept the state from before the dialog was cancelled, and were saved with it when another option was changed.
TEST_F(ContextSettingsPageTest, CancelledCheckBoxesAreResetToDefaults) {

  ContextSettingsPage page(nullptr);
  page.Load();
  EXPECT_EQ(DefaultCheckBoxStates(), CheckBoxStates(page));

  ToggleCheckBoxes(page);
  page.Reject();
  page.Load();
  EXPECT_EQ(DefaultCheckBoxStates(), CheckBoxStates(page));

}

// All check boxes are saved and loaded, and shown as they were saved after they were changed and cancelled.
TEST_F(ContextSettingsPageTest, SavedCheckBoxesAreKeptAfterCancel) {

  QMap<QString, bool> states;
  {
    ContextSettingsPage page(nullptr);
    page.Load();
    ToggleCheckBoxes(page);
    states = CheckBoxStates(page);
    page.Apply();
  }

  ContextSettingsPage page(nullptr);
  page.Load();
  EXPECT_EQ(states, CheckBoxStates(page));

  ToggleCheckBoxes(page);
  page.Reject();
  page.Load();
  EXPECT_EQ(states, CheckBoxStates(page));

}

// Regression test: options changed in the context view or the main window while the settings dialog was open were changed back when another option on the page was saved.
TEST_F(ContextSettingsPageTest, OptionsChangedOutsideThePageAreKept) {

  ContextSettingsPage page(nullptr);
  page.Load();
  page.Apply();

  const QMap<QString, QString> shared_options{
    {u"checkbox_album"_s, QLatin1String(ContextSettings::kSettingsGroup) + u'/' + QLatin1String(ContextSettings::kAlbum)},
    {u"checkbox_technical_data"_s, QLatin1String(ContextSettings::kSettingsGroup) + u'/' + QLatin1String(ContextSettings::kTechnicalData)},
    {u"checkbox_song_lyrics"_s, QLatin1String(ContextSettings::kSettingsGroup) + u'/' + QLatin1String(ContextSettings::kSongLyrics)},
    {u"checkbox_search_lyrics"_s, QLatin1String(ContextSettings::kSettingsGroup) + u'/' + QLatin1String(ContextSettings::kSearchLyrics)},
    {u"checkbox_search_cover"_s, QLatin1String(MainWindowSettings::kSettingsGroup) + u'/' + QLatin1String(MainWindowSettings::kSearchForCoverAuto)},
  };
  const QStringList names = shared_options.keys();
  for (const QString &name : names) {
    SCOPED_TRACE(name.toStdString());
    const QString key = shared_options.value(name);
    QCheckBox *checkbox = CheckBox(&page, name);
    ASSERT_NE(nullptr, checkbox);
    ASSERT_TRUE(Settings().contains(key));
    const bool changed = !Settings().value(key).toBool();
    Settings().setValue(key, changed);

    CheckBox(&page, u"checkbox_synced_lyrics_click_to_seek"_s)->toggle();
    page.Apply();
    EXPECT_EQ(changed, Settings().value(key).toBool());
    EXPECT_EQ(changed, checkbox->isChecked());

    // Changing it on the page is saved.
    checkbox->setChecked(!changed);
    page.Apply();
    EXPECT_EQ(!changed, Settings().value(key).toBool());
  }

}

}  // namespace
