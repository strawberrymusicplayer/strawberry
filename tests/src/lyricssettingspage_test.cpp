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

#include <memory>

#include "gtest_include.h"

#include <QString>
#include <QCheckBox>
#include <QLineEdit>
#include <QListWidget>
#include <QTest>

#include "includes/shared_ptr.h"
#include "settings/settings.h"
#include "constants/lyricssettings.h"
#include "lyrics/lyricsprovider.h"
#include "lyrics/lyricsproviders.h"
#include "lyrics/lyricssearchrequest.h"
#include "settings/lyricssettingspage.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

constexpr char kFakeSettingsGroup[] = "FakeLyricsProvider";

// A lyrics provider with built-in credentials, where the user can use other credentials.
class FakeLyricsProvider : public LyricsProvider {
 public:
  explicit FakeLyricsProvider(QObject *parent) : LyricsProvider(u"Fake"_s, true, true, false, nullptr, parent) {}

  bool has_compiled_api_credentials() const override { return true; }
  bool supports_custom_api_credentials() const override { return true; }
  QString api_credentials_settings_group() const override { return QLatin1String(kFakeSettingsGroup); }

 protected:
  void StartSearch(const int id, const LyricsSearchRequest &request) override {
    Q_UNUSED(id)
    Q_UNUSED(request)
  }
};

class LyricsSettingsPageTest : public ::testing::Test {
 protected:
  void SetUp() override { RemoveSettings(); }

  void TearDown() override { RemoveSettings(); }

  static void RemoveSettings() {
    Settings s;
    s.remove(QLatin1String(LyricsSettings::kSettingsGroup));
    s.remove(QLatin1String(kFakeSettingsGroup));
    // The page is always saved when there are no lyrics settings yet.
    s.beginGroup(LyricsSettings::kSettingsGroup);
    s.setValue(LyricsSettings::kProviders, u"Fake"_s);
  }

  static SharedPtr<LyricsProviders> Providers() {
    const SharedPtr<LyricsProviders> lyrics_providers = make_shared<LyricsProviders>();
    lyrics_providers->AddProvider(new FakeLyricsProvider(&*lyrics_providers));
    return lyrics_providers;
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
  static void SelectProvider(const LyricsSettingsPage &page) { page.findChild<QListWidget*>(u"providers"_s)->setCurrentRow(0); }

  static QCheckBox *CustomCredentialsCheckBox(const LyricsSettingsPage &page) { return page.findChild<QCheckBox*>(u"checkbox_custom_api_credentials"_s); }

  // Replaces the text of the field like the user does.
  static void TypeText(const LyricsSettingsPage &page, const QString &name, const QString &text) {
    QLineEdit *lineedit = page.findChild<QLineEdit*>(name);
    lineedit->selectAll();
    QTest::keyClick(lineedit, Qt::Key_Delete);
    QTest::keyClicks(lineedit, text);
  }
};

// Regression test: the page only compared the fields with their values from before the provider was selected, when they were empty.
TEST_F(LyricsSettingsPageTest, ClearedCredentialsAreSaved) {

  SetSavedCredentials(true, u"id"_s, u"secret"_s);

  LyricsSettingsPage page(nullptr, Providers());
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

// Without the fix, the built-in credentials could not be used again after choosing to use other credentials without entering any.
TEST_F(LyricsSettingsPageTest, UncheckedCustomCredentialsAreSaved) {

  SetSavedCredentials(true, QString(), QString());

  LyricsSettingsPage page(nullptr, Providers());
  page.Load();
  SelectProvider(page);
  ASSERT_TRUE(CustomCredentialsCheckBox(page)->isChecked());
  CustomCredentialsCheckBox(page)->click();
  page.Accept();

  EXPECT_FALSE(SavedUseCustomCredentials());

}

// The cancelled text is still in the field when the settings are opened again.
TEST_F(LyricsSettingsPageTest, CredentialsEnteredAgainAfterCancelAreSaved) {

  SetSavedCredentials(true, u"id"_s, u"secret"_s);

  LyricsSettingsPage page(nullptr, Providers());
  page.Load();
  SelectProvider(page);
  TypeText(page, u"lineedit_api_credential_id"_s, u"new"_s);
  page.Reject();
  EXPECT_EQ(u"id"_s, SavedCredential(u"client_id"_s));

  page.Load();
  SelectProvider(page);
  TypeText(page, u"lineedit_api_credential_id"_s, u"new"_s);
  // The secret is not changed.
  page.Accept();
  EXPECT_EQ(u"new"_s, SavedCredential(u"client_id"_s));
  EXPECT_EQ(u"secret"_s, SavedCredential(u"client_secret"_s));
  EXPECT_TRUE(SavedUseCustomCredentials());

}

}  // namespace
