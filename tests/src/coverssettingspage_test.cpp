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

#include <memory>

#include "gtest_include.h"

#include <QString>
#include <QStringList>
#include <QCheckBox>
#include <QLineEdit>
#include <QListWidget>
#include <QTest>

#include "includes/shared_ptr.h"
#include "settings/settings.h"
#include "constants/coverssettings.h"
#include "covermanager/albumcoverloaderoptions.h"
#include "covermanager/coverprovider.h"
#include "covermanager/coverproviders.h"
#include "settings/coverssettingspage.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

constexpr char kFakeSettingsGroup[] = "FakeCoverProvider";

// A cover provider with built-in credentials, where the user can use other credentials.
class FakeCoverProvider : public CoverProvider {
 public:
  explicit FakeCoverProvider(QObject *parent) : CoverProvider(u"Fake"_s, true, true, 1.0, true, true, nullptr, parent) {}

  bool has_compiled_api_credentials() const override { return true; }
  bool supports_custom_api_credentials() const override { return true; }
  QString api_credentials_settings_group() const override { return QLatin1String(kFakeSettingsGroup); }

  bool StartSearch(const QString &artist, const QString &album, const QString &title, const int id) override {
    Q_UNUSED(artist)
    Q_UNUSED(album)
    Q_UNUSED(title)
    Q_UNUSED(id)
    return false;
  }
};

class CoversSettingsPageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Settings s;
    s.remove(QLatin1String(CoversSettings::kSettingsGroup));
    s.remove(QLatin1String(kFakeSettingsGroup));
  }

  void TearDown() override {
    Settings s;
    s.remove(QLatin1String(CoversSettings::kSettingsGroup));
    s.remove(QLatin1String(kFakeSettingsGroup));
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

  static SharedPtr<CoverProviders> ProvidersWithCredentials() {
    const SharedPtr<CoverProviders> cover_providers = make_shared<CoverProviders>();
    cover_providers->AddProvider(new FakeCoverProvider(&*cover_providers));
    return cover_providers;
  }

  // The credentials saved for the provider.
  static void SetSavedCredentials(const bool use_custom_api_credentials, const QString &id, const QString &secret) {
    Settings s;
    s.beginGroup(QLatin1String(kFakeSettingsGroup));
    s.setValue(u"use_custom_api_credentials"_s, use_custom_api_credentials);
    s.setValue(u"client_id"_s, id);
    s.setValue(u"client_secret"_s, secret);
  }

  static bool SavedUseCustomCredentials() {
    Settings s;
    s.beginGroup(QLatin1String(kFakeSettingsGroup));
    return s.value(u"use_custom_api_credentials"_s).toBool();
  }

  static QString SavedCredential(const QString &key) {
    Settings s;
    s.beginGroup(QLatin1String(kFakeSettingsGroup));
    return s.value(key).toString();
  }

  // Selects the only provider, which shows its credentials.
  static void SelectProvider(const CoversSettingsPage &page) { page.findChild<QListWidget*>(u"providers"_s)->setCurrentRow(0); }

  static QCheckBox *CustomCredentialsCheckBox(const CoversSettingsPage &page) { return page.findChild<QCheckBox*>(u"checkbox_custom_api_credentials"_s); }

  // Replaces the text of the field like the user does.
  static void TypeText(const CoversSettingsPage &page, const QString &name, const QString &text) {
    QLineEdit *lineedit = page.findChild<QLineEdit*>(name);
    lineedit->selectAll();
    QTest::keyClick(lineedit, Qt::Key_Delete);
    QTest::keyClicks(lineedit, text);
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

// Regression test: the page only compared the fields with their values from before the provider was selected, when they were empty.
TEST_F(CoversSettingsPageTest, ClearedCredentialsAreSaved) {

  SetSavedCredentials(true, u"id"_s, u"secret"_s);
  // The page is always saved when there are no cover settings yet.
  AcceptSettings();

  CoversSettingsPage page(nullptr, ProvidersWithCredentials());
  page.Load();
  SelectProvider(page);
  TypeText(page, u"lineedit_api_credential_id"_s, QString());
  TypeText(page, u"lineedit_api_credential_secret"_s, QString());
  CustomCredentialsCheckBox(page)->click();
  page.Accept();

  EXPECT_FALSE(SavedUseCustomCredentials());
  EXPECT_EQ(QString(), SavedCredential(u"client_id"_s));
  EXPECT_EQ(QString(), SavedCredential(u"client_secret"_s));

}

}  // namespace
