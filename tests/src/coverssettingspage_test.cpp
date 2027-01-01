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

#include <memory>

#include "gtest_include.h"

#include <QString>
#include <QStringList>

#include "includes/shared_ptr.h"
#include "settings/settings.h"
#include "constants/coverssettings.h"
#include "covermanager/albumcoverloaderoptions.h"
#include "covermanager/coverproviders.h"
#include "settings/coverssettingspage.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

class CoversSettingsPageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Settings s;
    s.remove(QLatin1String(CoversSettings::kSettingsGroup));
  }

  void TearDown() override {
    Settings s;
    s.remove(QLatin1String(CoversSettings::kSettingsGroup));
  }

  // Opens the settings and presses OK without changing anything.
  static void AcceptSettings() {
    CoversSettingsPage page(nullptr, make_shared<CoverProviders>());
    page.Load();
    page.Accept();
  }

  static bool HasSavedTypes() {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    return s.contains(CoversSettings::kTypes);
  }
};

// Regression test: the default order of the cover types was not the same as in the settings, so embedded covers were shown instead of the cover set by the user, until the settings were saved.
TEST_F(CoversSettingsPageTest, DefaultCoverTypesAreTheSameAfterSaving) {

  const AlbumCoverLoaderOptions::Types default_types = AlbumCoverLoaderOptions::LoadTypes();
  EXPECT_EQ(AlbumCoverLoaderOptions::Types() << AlbumCoverLoaderOptions::Type::Unset << AlbumCoverLoaderOptions::Type::Manual << AlbumCoverLoaderOptions::Type::Embedded << AlbumCoverLoaderOptions::Type::Automatic, default_types);

  ASSERT_FALSE(HasSavedTypes());
  AcceptSettings();
  ASSERT_TRUE(HasSavedTypes());
  EXPECT_EQ(default_types, AlbumCoverLoaderOptions::LoadTypes());

}

// The order chosen by the user is kept.
TEST_F(CoversSettingsPageTest, SavedCoverTypesAreKept) {

  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kTypes, QStringList() << u"art_embedded"_s << u"art_manual"_s);
  }
  const AlbumCoverLoaderOptions::Types saved_types = AlbumCoverLoaderOptions::Types() << AlbumCoverLoaderOptions::Type::Embedded << AlbumCoverLoaderOptions::Type::Manual;
  EXPECT_EQ(saved_types, AlbumCoverLoaderOptions::LoadTypes());

  // Save() also saves when nothing was changed.
  CoversSettingsPage page(nullptr, make_shared<CoverProviders>());
  page.Load();
  page.Save();
  EXPECT_EQ(saved_types, AlbumCoverLoaderOptions::LoadTypes());

}

}  // namespace
