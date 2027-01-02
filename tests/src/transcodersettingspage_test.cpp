/*
 * Strawberry Music Player
 * Copyright 2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <gst/gst.h>

#include "gtest_include.h"

#include <QSlider>
#include <QString>

#include "settings/settings.h"
#include "settings/transcodersettingspage.h"
#include "transcoder/transcoderoptionsflac.h"
#include "transcoder/transcoderoptionsmp3.h"
#include "transcoder/transcoderoptionsopus.h"

using namespace Qt::Literals::StringLiterals;

namespace {

class TranscoderSettingsPageTest : public ::testing::Test {
 protected:
  // The AAC options look up the encoder in the GStreamer registry when they're created.
  static void SetUpTestSuite() { gst_init(nullptr, nullptr); }

  void SetUp() override { RemoveSettings(); }
  void TearDown() override { RemoveSettings(); }

  static void RemoveSettings() { Settings().remove(u"Transcoder"_s); }

  static int SavedValue(const QString &key) { return Settings().value(u"Transcoder/"_s + key, -1).toInt(); }

  // Changes the FLAC quality like the options dialog of the transcode dialog.
  static void SaveFLACQuality(const int quality) {
    TranscoderOptionsFLAC options;
    options.Load();
    options.findChild<QSlider*>(u"quality"_s)->setValue(quality);
    options.Save();
  }

  static QSlider *FLACQuality(const TranscoderSettingsPage &page) { return page.findChild<TranscoderOptionsFLAC*>()->findChild<QSlider*>(u"quality"_s); }
  static QSlider *MP3Bitrate(const TranscoderSettingsPage &page) { return page.findChild<TranscoderOptionsMP3*>()->findChild<QSlider*>(u"bitrate_slider"_s); }
  static QSlider *OpusBitrate(const TranscoderSettingsPage &page) { return page.findChild<TranscoderOptionsOpus*>()->findChild<QSlider*>(u"bitrate_slider"_s); }
};

// Regression test: the page is always saved when it was shown, so options changed in the transcode dialog while the settings dialog was open were changed back, also when nothing was changed on the page.
TEST_F(TranscoderSettingsPageTest, OptionsChangedInTranscodeDialogAreKept) {

  SaveFLACQuality(5);

  TranscoderSettingsPage page(nullptr);
  page.show();
  page.Load();
  ASSERT_EQ(5, FLACQuality(page)->value());

  SaveFLACQuality(8);
  page.Apply();
  EXPECT_EQ(8, SavedValue(u"flacenc/quality"_s));
  EXPECT_EQ(8, FLACQuality(page)->value());

  // The options of another encoder were changed on the page.
  SaveFLACQuality(3);
  MP3Bitrate(page)->setValue(192);
  page.Apply();
  EXPECT_EQ(192, SavedValue(u"lamemp3enc/bitrate"_s));
  EXPECT_EQ(3, SavedValue(u"flacenc/quality"_s));
  EXPECT_EQ(3, FLACQuality(page)->value());

  // Options changed on the page are saved.
  FLACQuality(page)->setValue(7);
  page.Apply();
  EXPECT_EQ(7, SavedValue(u"flacenc/quality"_s));

}

// The transcoder only sets saved options, so the options shown are also saved when they weren't changed, otherwise the encoders would use their own defaults.
TEST_F(TranscoderSettingsPageTest, ShownDefaultsAreSaved) {

  TranscoderSettingsPage page(nullptr);
  page.show();
  page.Load();
  page.Apply();
  EXPECT_EQ(FLACQuality(page)->value(), SavedValue(u"flacenc/quality"_s));
  EXPECT_EQ(MP3Bitrate(page)->value(), SavedValue(u"lamemp3enc/bitrate"_s));
  EXPECT_EQ(OpusBitrate(page)->value() * 1000, SavedValue(u"opusenc/bitrate"_s));

}

}  // namespace
