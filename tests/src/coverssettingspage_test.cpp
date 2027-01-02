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

#include <QList>
#include <QString>
#include <QStringList>
#include <QCheckBox>
#include <QLabel>
#include <QColor>
#include <QLineEdit>
#include <QListWidget>
#include <QPalette>
#include <QPushButton>
#include <QRadioButton>
#include <QTest>

#include "messageboxreader.h"
#include "includes/shared_ptr.h"
#include "settings/settings.h"
#include "constants/coverssettings.h"
#include "covermanager/albumcoverloaderoptions.h"
#include "covermanager/coverprovider.h"
#include "covermanager/coverproviders.h"
#include "covermanager/lastfmcoverprovider.h"
#include "network/networkaccessmanager.h"
#include "settings/coverssettingspage.h"
#include "widgets/loginstatewidget.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

constexpr char kFakeSettingsGroup[] = "FakeCoverProvider";

// A cover provider with built-in credentials, where the user can use other credentials.
class FakeCoverProvider : public CoverProvider {
 public:
  explicit FakeCoverProvider(QObject *parent, const QString &name = u"Fake"_s) : CoverProvider(name, true, true, 1.0, true, true, nullptr, parent) {}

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

  static void SetSavedPattern(const QString &pattern) {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSavePattern, pattern);
  }

  static QString SavedPattern() {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    return s.value(CoversSettings::kSavePattern).toString();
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

  static QListWidget *CoverTypes(const CoversSettingsPage &page) { return page.findChild<QListWidget*>(u"types"_s); }

  static void ClickCoverType(const CoversSettingsPage &page, const int row, const Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    QListWidget *types = CoverTypes(page);
    QTest::mouseClick(types->viewport(), Qt::LeftButton, modifiers, types->visualItemRect(types->item(row)).center());
  }

  static bool MoveUpEnabled(const CoversSettingsPage &page) { return page.findChild<QPushButton*>(u"types_up"_s)->isEnabled(); }
  static bool MoveDownEnabled(const CoversSettingsPage &page) { return page.findChild<QPushButton*>(u"types_down"_s)->isEnabled(); }

  // The pattern can only be changed when covers are saved in the album directory.
  static void TypePattern(const CoversSettingsPage &page, const QString &pattern) {
    page.findChild<QRadioButton*>(u"radiobutton_save_albumcover_albumdir"_s)->click();
    TypeText(page, u"lineedit_cover_pattern"_s, pattern);
    ASSERT_EQ(pattern, page.findChild<QLineEdit*>(u"lineedit_cover_pattern"_s)->text());
  }

  // Providers with the saved settings, like after the application is started.
  static SharedPtr<CoverProviders> ProvidersWithNames(const QStringList &names) {
    const SharedPtr<CoverProviders> cover_providers = make_shared<CoverProviders>();
    for (const QString &name : names) {
      cover_providers->AddProvider(new FakeCoverProvider(&*cover_providers, name));
    }
    cover_providers->ReloadSettings();
    return cover_providers;
  }

  // The names of the providers in the order they are shown, the disabled providers are in parentheses.
  static QStringList ShownProviders(const SharedPtr<CoverProviders> cover_providers) {
    CoversSettingsPage page(nullptr, cover_providers);
    page.Load();
    const QListWidget *list = page.findChild<QListWidget*>(u"providers"_s);
    QStringList names;
    for (int i = 0; i < list->count(); ++i) {
      const QString name = list->item(i)->text();
      names << (list->item(i)->checkState() == Qt::Checked ? name : QString(u'(' + name + u')'));
    }
    return names;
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

// Regression test: the cover filename pattern was not reset when none was saved, so a cancelled pattern was shown again, and saved with the other settings.
TEST_F(CoversSettingsPageTest, CancelledPatternIsNotShownOrSaved) {

  CoversSettingsPage page(nullptr, make_shared<CoverProviders>());
  page.Load();
  QLineEdit *lineedit_cover_pattern = page.findChild<QLineEdit*>(u"lineedit_cover_pattern"_s);
  EXPECT_EQ(QLatin1String(CoversSettings::kDefaultSavePattern), lineedit_cover_pattern->text());

  TypePattern(page, u"cancelled"_s);
  page.Reject();
  page.Load();
  EXPECT_EQ(QLatin1String(CoversSettings::kDefaultSavePattern), lineedit_cover_pattern->text());

  page.Accept();
  EXPECT_EQ(QLatin1String(CoversSettings::kDefaultSavePattern), SavedPattern());

}

// Regression test: the default pattern was shown when the saved pattern was empty, and saved instead of it when another setting was changed.
TEST_F(CoversSettingsPageTest, EmptyPatternIsKept) {

  SetSavedPattern(QString());

  CoversSettingsPage page(nullptr, make_shared<CoverProviders>());
  page.Load();
  EXPECT_EQ(QString(), page.findChild<QLineEdit*>(u"lineedit_cover_pattern"_s)->text());

  page.findChild<QCheckBox*>(u"checkbox_cover_overwrite"_s)->click();
  page.Accept();
  EXPECT_EQ(QString(), SavedPattern());

}

TEST_F(CoversSettingsPageTest, SavedPatternIsShownAfterCancel) {

  SetSavedPattern(u"saved"_s);

  CoversSettingsPage page(nullptr, make_shared<CoverProviders>());
  page.Load();
  TypePattern(page, u"cancelled"_s);
  page.Reject();
  page.Load();
  EXPECT_EQ(u"saved"_s, page.findChild<QLineEdit*>(u"lineedit_cover_pattern"_s)->text());

}

// Regression test: when a cover type was deselected and selected again, the buttons to move it stayed disabled.
TEST_F(CoversSettingsPageTest, CoverTypeCanBeMovedWhenSelectedAgain) {

  CoversSettingsPage page(nullptr, make_shared<CoverProviders>());
  page.Load();
  page.resize(800, 1200);
  page.show();
  ASSERT_LT(2, CoverTypes(page)->count());

  ClickCoverType(page, 1);
  EXPECT_TRUE(MoveUpEnabled(page));
  EXPECT_TRUE(MoveDownEnabled(page));

  ClickCoverType(page, 1, Qt::ControlModifier);
  ASSERT_TRUE(CoverTypes(page)->selectedItems().isEmpty());
  EXPECT_FALSE(MoveUpEnabled(page));
  EXPECT_FALSE(MoveDownEnabled(page));

  ClickCoverType(page, 1);
  ASSERT_EQ(1, CoverTypes(page)->selectedItems().count());
  EXPECT_TRUE(MoveUpEnabled(page));
  EXPECT_TRUE(MoveDownEnabled(page));

  const QString type = CoverTypes(page)->item(1)->text();
  page.findChild<QPushButton*>(u"types_up"_s)->click();
  EXPECT_EQ(type, CoverTypes(page)->item(0)->text());
  EXPECT_FALSE(MoveUpEnabled(page));
  EXPECT_TRUE(MoveDownEnabled(page));

}

// Regression test: the buttons to move a cover type were enabled when the settings were opened the first time, when no cover type was selected.
TEST_F(CoversSettingsPageTest, CoverTypeCanNotBeMovedWhenNoneIsSelected) {

  CoversSettingsPage page(nullptr, make_shared<CoverProviders>());
  page.Load();
  EXPECT_FALSE(MoveUpEnabled(page));
  EXPECT_FALSE(MoveDownEnabled(page));

  CoverTypes(page)->setCurrentRow(1);
  ASSERT_TRUE(MoveUpEnabled(page));
  ASSERT_TRUE(MoveDownEnabled(page));

  page.Reject();
  page.Load();
  ASSERT_TRUE(CoverTypes(page)->selectedItems().isEmpty());
  EXPECT_FALSE(MoveUpEnabled(page));
  EXPECT_FALSE(MoveDownEnabled(page));

}

// Regression test: unchecked cover types were only greyed out after they were toggled, not when the settings were loaded.
TEST_F(CoversSettingsPageTest, UncheckedCoverTypesAreGreyedOut) {

  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kTypes, QStringList() << u"art_embedded"_s << u"art_manual"_s);
  }

  CoversSettingsPage page(nullptr, make_shared<CoverProviders>());
  const QColor checked_color = page.palette().color(QPalette::Active, QPalette::Text);
  const QColor unchecked_color = page.palette().color(QPalette::Disabled, QPalette::Text);
  ASSERT_NE(checked_color, unchecked_color);

  page.Load();

  const QListWidget *types = CoverTypes(page);
  ASSERT_EQ(AlbumCoverLoaderOptions::DefaultTypes().count(), types->count());
  for (int i = 0; i < types->count(); ++i) {
    SCOPED_TRACE(types->item(i)->text().toStdString());
    EXPECT_EQ(i < 2 ? Qt::Checked : Qt::Unchecked, types->item(i)->checkState());
    EXPECT_EQ(i < 2 ? checked_color : unchecked_color, types->item(i)->foreground().color());
  }

}

// Regression test: the error of a failed login can have text from the web browser or the server, and was shown as HTML when it had HTML tags.
TEST_F(CoversSettingsPageTest, LoginErrorIsShownAsPlainText) {

  const SharedPtr<CoverProviders> cover_providers = ProvidersWithCredentials();
  CoversSettingsPage page(nullptr, cover_providers);
  page.Load();
  page.show();
  SelectProvider(page);
  page.findChild<QPushButton*>(u"button_authenticate"_s)->click();

  const QString error = u"Access denied, <a href=\"https://example.com/\">log in here</a>"_s;
  const MessageBoxReader messagebox_reader;
  Q_EMIT cover_providers->ProviderByName(u"Fake"_s)->AuthenticationFailure(error);
  EXPECT_EQ(QStringList() << error, messagebox_reader.texts());
  EXPECT_EQ(QList<Qt::TextFormat>() << Qt::PlainText, messagebox_reader.text_formats());

}

// Regression test: the Last.fm cover provider only uses the API key, but it was shown with a login, which never finished.
TEST_F(CoversSettingsPageTest, LastFmDoesNotNeedAuthentication) {

  const SharedPtr<CoverProviders> cover_providers = make_shared<CoverProviders>();
  cover_providers->AddProvider(new LastFmCoverProvider(make_shared<NetworkAccessManager>()));
  CoversSettingsPage page(nullptr, cover_providers);
  page.Load();
  SelectProvider(page);

  const QLabel *label_auth_info = page.findChild<QLabel*>(u"label_auth_info"_s);
  const QPushButton *button_authenticate = page.findChild<QPushButton*>(u"button_authenticate"_s);
  const LoginStateWidget *login_state = page.findChild<LoginStateWidget*>(u"login_state"_s);
  ASSERT_NE(nullptr, label_auth_info);
  ASSERT_NE(nullptr, button_authenticate);
  ASSERT_NE(nullptr, login_state);
  EXPECT_EQ(u"Last.fm does not need authentication."_s, label_auth_info->text());
  EXPECT_FALSE(button_authenticate->isVisibleTo(&page));
  EXPECT_FALSE(login_state->isVisibleTo(&page));

}

// Regression test: only the order of the enabled providers was saved, so the disabled providers were moved to the end the next time the settings were loaded.
TEST_F(CoversSettingsPageTest, OrderOfDisabledProvidersIsSaved) {

  const QStringList names = QStringList() << u"First"_s << u"Second"_s << u"Third"_s;

  {
    CoversSettingsPage page(nullptr, ProvidersWithNames(names));
    page.Load();
    page.findChild<QListWidget*>(u"providers"_s)->item(1)->setCheckState(Qt::Unchecked);
    page.Accept();
  }
  EXPECT_EQ(QStringList() << u"First"_s << u"(Second)"_s << u"Third"_s, ShownProviders(ProvidersWithNames(names)));

  // Move the disabled provider to the top.
  {
    CoversSettingsPage page(nullptr, ProvidersWithNames(names));
    page.Load();
    page.findChild<QListWidget*>(u"providers"_s)->setCurrentRow(1);
    page.findChild<QPushButton*>(u"providers_up"_s)->click();
    page.Accept();
  }
  const SharedPtr<CoverProviders> cover_providers = ProvidersWithNames(names);
  EXPECT_EQ(QStringList() << u"(Second)"_s << u"First"_s << u"Third"_s, ShownProviders(cover_providers));

  // The order is the same when the settings are loaded again.
  cover_providers->ReloadSettings();
  EXPECT_EQ(QStringList() << u"(Second)"_s << u"First"_s << u"Third"_s, ShownProviders(cover_providers));

}

// Settings saved by previous versions only have the enabled providers, and a provider added in a new version is not in the saved order.
TEST_F(CoversSettingsPageTest, ProvidersWithoutSavedOrderAreLast) {

  const QStringList names = QStringList() << u"First"_s << u"Second"_s << u"Third"_s << u"Fourth"_s;

  Settings s;
  s.beginGroup(CoversSettings::kSettingsGroup);
  s.setValue(CoversSettings::kProviders, QStringList() << u"Third"_s << u"First"_s);
  s.sync();
  EXPECT_EQ(QStringList() << u"Third"_s << u"First"_s << u"(Second)"_s << u"(Fourth)"_s, ShownProviders(ProvidersWithNames(names)));

  s.setValue(CoversSettings::kProvidersOrder, QStringList() << u"Second"_s << u"Removed"_s << u"Third"_s << u"First"_s);
  s.sync();
  EXPECT_EQ(QStringList() << u"(Second)"_s << u"Third"_s << u"First"_s << u"(Fourth)"_s, ShownProviders(ProvidersWithNames(names)));

}

}  // namespace
