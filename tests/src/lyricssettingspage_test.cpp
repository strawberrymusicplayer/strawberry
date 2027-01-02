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

#include <QCoreApplication>
#include <QList>
#include <QString>
#include <QStringList>
#include <QCheckBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QMessageBox>
#include <QApplication>
#include <QTimer>
#include <QTranslator>
#include <QWidget>
#include <QTest>

#include "messageboxreader.h"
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
  explicit FakeLyricsProvider(const QString &name, QObject *parent, const bool authentication_required = true) : LyricsProvider(name, true, authentication_required, false, nullptr, parent) {}

  bool has_compiled_api_credentials() const override { return true; }
  bool supports_custom_api_credentials() const override { return true; }
  QString api_credentials_settings_group() const override { return QLatin1String(kFakeSettingsGroup); }

 protected:
  void StartSearch(const int id, const LyricsSearchRequest &request) override {
    Q_UNUSED(id)
    Q_UNUSED(request)
  }
};

// Translates the texts of the page by adding a prefix.
class TestTranslator : public QTranslator {
 public:
  bool isEmpty() const override { return false; }
  QString translate(const char *context, const char *source_text, const char *disambiguation, int n) const override {
    Q_UNUSED(disambiguation)
    Q_UNUSED(n)
    return QLatin1String(context) == "LyricsSettingsPage"_L1 ? u"Translated: "_s + QString::fromUtf8(source_text) : QString();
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
    lyrics_providers->AddProvider(new FakeLyricsProvider(u"Fake"_s, &*lyrics_providers));
    lyrics_providers->AddProvider(new FakeLyricsProvider(u"Other"_s, &*lyrics_providers));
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

  // Selects the first provider by default, which shows its credentials.
  static void SelectProvider(const LyricsSettingsPage &page, const int row = 0) { page.findChild<QListWidget*>(u"providers"_s)->setCurrentRow(row); }

  static QPushButton *LoginButton(const LyricsSettingsPage &page) { return page.findChild<QPushButton*>(u"button_authenticate"_s); }

  static bool ShowsLoggedIn(const LyricsSettingsPage &page) { return !page.findChild<QWidget*>(u"signed_in"_s)->isHidden(); }

  static bool ShowsLoginInProgress(const LyricsSettingsPage &page) { return !page.findChild<QWidget*>(u"busy"_s)->isHidden(); }

  static QCheckBox *CustomCredentialsCheckBox(const LyricsSettingsPage &page) { return page.findChild<QCheckBox*>(u"checkbox_custom_api_credentials"_s); }

  // Replaces the text of the field like the user does.
  static void TypeText(const LyricsSettingsPage &page, const QString &name, const QString &text) {
    QLineEdit *lineedit = page.findChild<QLineEdit*>(name);
    lineedit->selectAll();
    QTest::keyClick(lineedit, Qt::Key_Delete);
    QTest::keyClicks(lineedit, text);
  }

  // Providers with the saved settings, like after the application is started.
  static SharedPtr<LyricsProviders> ProvidersWithNames(const QStringList &names) {
    const SharedPtr<LyricsProviders> lyrics_providers = make_shared<LyricsProviders>();
    for (const QString &name : names) {
      lyrics_providers->AddProvider(new FakeLyricsProvider(name, &*lyrics_providers));
    }
    lyrics_providers->ReloadSettings();
    return lyrics_providers;
  }

  // The names of the providers in the order they are shown, the disabled providers are in parentheses.
  static QStringList ShownProviders(const SharedPtr<LyricsProviders> lyrics_providers) {
    LyricsSettingsPage page(nullptr, lyrics_providers);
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

// Regression test: the page ignored the login when another provider was selected while waiting for it.
TEST_F(LyricsSettingsPageTest, LoginIsShownAfterSwitchingProvider) {

  const SharedPtr<LyricsProviders> lyrics_providers = Providers();
  LyricsSettingsPage page(nullptr, lyrics_providers);
  page.show();
  page.Load();
  SelectProvider(page);
  LoginButton(page)->click();
  EXPECT_TRUE(ShowsLoginInProgress(page));

  SelectProvider(page, 1);
  SelectProvider(page);
  Q_EMIT lyrics_providers->ProviderByName(u"Fake"_s)->AuthenticationSuccess();
  EXPECT_TRUE(ShowsLoggedIn(page));

}

// The login of a provider which isn't selected must not be shown for the selected provider.
TEST_F(LyricsSettingsPageTest, LoginOfOtherProviderIsNotShown) {

  const SharedPtr<LyricsProviders> lyrics_providers = Providers();
  LyricsSettingsPage page(nullptr, lyrics_providers);
  page.show();
  page.Load();
  SelectProvider(page);
  LoginButton(page)->click();

  SelectProvider(page, 1);
  Q_EMIT lyrics_providers->ProviderByName(u"Fake"_s)->AuthenticationSuccess();
  EXPECT_FALSE(ShowsLoggedIn(page));

}

// The login can end while another settings page is shown, then there is no message.
TEST_F(LyricsSettingsPageTest, LoginIsUpdatedWhenPageIsHidden) {

  const SharedPtr<LyricsProviders> lyrics_providers = Providers();
  LyricsProvider *provider = lyrics_providers->ProviderByName(u"Fake"_s);
  LyricsSettingsPage page(nullptr, lyrics_providers);
  page.Load();
  SelectProvider(page);

  LoginButton(page)->click();
  Q_EMIT provider->AuthenticationFailure(u"Failed"_s);
  EXPECT_FALSE(ShowsLoginInProgress(page));
  EXPECT_TRUE(LoginButton(page)->isEnabled());

  LoginButton(page)->click();
  Q_EMIT provider->AuthenticationSuccess();
  EXPECT_FALSE(ShowsLoginInProgress(page));
  EXPECT_TRUE(ShowsLoggedIn(page));

}

// When the login is started again, because the first one never ended, there is only one message.
TEST_F(LyricsSettingsPageTest, FailedLoginIsShownOnce) {

  const SharedPtr<LyricsProviders> lyrics_providers = Providers();
  LyricsSettingsPage page(nullptr, lyrics_providers);
  page.show();
  page.Load();
  SelectProvider(page);
  LoginButton(page)->click();
  SelectProvider(page, 1);
  SelectProvider(page);
  LoginButton(page)->click();

  int messages = 0;
  QTimer timer;
  QObject::connect(&timer, &QTimer::timeout, &timer, [&messages]() {
    QMessageBox *messagebox = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
    if (!messagebox) return;
    ++messages;
    messagebox->accept();
  });
  timer.start(10);
  Q_EMIT lyrics_providers->ProviderByName(u"Fake"_s)->AuthenticationFailure(u"Failed"_s);
  timer.stop();

  EXPECT_EQ(1, messages);
  EXPECT_FALSE(ShowsLoggedIn(page));
  EXPECT_FALSE(ShowsLoginInProgress(page));
  EXPECT_TRUE(LoginButton(page)->isEnabled());

}

// Regression test: whether a provider needs authentication was always shown in English.
TEST_F(LyricsSettingsPageTest, AuthenticationInfoIsTranslated) {

  const SharedPtr<LyricsProviders> lyrics_providers = make_shared<LyricsProviders>();
  lyrics_providers->AddProvider(new FakeLyricsProvider(u"Fake"_s, &*lyrics_providers, true));
  lyrics_providers->AddProvider(new FakeLyricsProvider(u"Other"_s, &*lyrics_providers, false));

  LyricsSettingsPage page(nullptr, lyrics_providers);
  page.Load();
  const QLabel *auth_info = page.findChild<QLabel*>(u"label_auth_info"_s);
  ASSERT_NE(nullptr, auth_info);

  TestTranslator translator;
  ASSERT_TRUE(QCoreApplication::installTranslator(&translator));
  SelectProvider(page);
  EXPECT_EQ(u"Translated: Fake needs authentication."_s, auth_info->text());
  SelectProvider(page, 1);
  EXPECT_EQ(u"Translated: Other does not need authentication."_s, auth_info->text());
  QCoreApplication::removeTranslator(&translator);

}

// Regression test: the error of a failed login can have text from the web browser or the server, and was shown as HTML when it had HTML tags.
TEST_F(LyricsSettingsPageTest, LoginErrorIsShownAsPlainText) {

  const SharedPtr<LyricsProviders> lyrics_providers = Providers();
  LyricsSettingsPage page(nullptr, lyrics_providers);
  page.Load();
  page.show();
  SelectProvider(page);
  page.findChild<QPushButton*>(u"button_authenticate"_s)->click();

  const QString error = u"Access denied, <a href=\"https://example.com/\">log in here</a>"_s;
  const MessageBoxReader messagebox_reader;
  Q_EMIT lyrics_providers->ProviderByName(u"Fake"_s)->AuthenticationFailure(error);
  EXPECT_EQ(QStringList() << error, messagebox_reader.texts());
  EXPECT_EQ(QList<Qt::TextFormat>() << Qt::PlainText, messagebox_reader.text_formats());

}

// Regression test: only the order of the enabled providers was saved, so the disabled providers were moved to the end the next time the settings were loaded.
TEST_F(LyricsSettingsPageTest, OrderOfDisabledProvidersIsSaved) {

  const QStringList names = QStringList() << u"First"_s << u"Second"_s << u"Third"_s;

  {
    Settings s;
    s.beginGroup(LyricsSettings::kSettingsGroup);
    s.setValue(LyricsSettings::kProviders, names);
  }

  {
    LyricsSettingsPage page(nullptr, ProvidersWithNames(names));
    page.Load();
    page.findChild<QListWidget*>(u"providers"_s)->item(1)->setCheckState(Qt::Unchecked);
    page.Accept();
  }
  EXPECT_EQ(QStringList() << u"First"_s << u"(Second)"_s << u"Third"_s, ShownProviders(ProvidersWithNames(names)));

  // Move the disabled provider to the top.
  {
    LyricsSettingsPage page(nullptr, ProvidersWithNames(names));
    page.Load();
    page.findChild<QListWidget*>(u"providers"_s)->setCurrentRow(1);
    page.findChild<QPushButton*>(u"providers_up"_s)->click();
    page.Accept();
  }
  const SharedPtr<LyricsProviders> lyrics_providers = ProvidersWithNames(names);
  EXPECT_EQ(QStringList() << u"(Second)"_s << u"First"_s << u"Third"_s, ShownProviders(lyrics_providers));

  // The order is the same when the settings are loaded again.
  lyrics_providers->ReloadSettings();
  EXPECT_EQ(QStringList() << u"(Second)"_s << u"First"_s << u"Third"_s, ShownProviders(lyrics_providers));

}

// Settings saved by previous versions only have the enabled providers, and a provider added in a new version is not in the saved order.
TEST_F(LyricsSettingsPageTest, ProvidersWithoutSavedOrderAreLast) {

  const QStringList names = QStringList() << u"First"_s << u"Second"_s << u"Third"_s << u"Fourth"_s;

  Settings s;
  s.beginGroup(LyricsSettings::kSettingsGroup);
  s.setValue(LyricsSettings::kProviders, QStringList() << u"Third"_s << u"First"_s);
  s.sync();
  EXPECT_EQ(QStringList() << u"Third"_s << u"First"_s << u"(Second)"_s << u"(Fourth)"_s, ShownProviders(ProvidersWithNames(names)));

  s.setValue(LyricsSettings::kProvidersOrder, QStringList() << u"Second"_s << u"Removed"_s << u"Third"_s << u"First"_s);
  s.sync();
  EXPECT_EQ(QStringList() << u"(Second)"_s << u"Third"_s << u"First"_s << u"(Fourth)"_s, ShownProviders(ProvidersWithNames(names)));

}

// A login which is waiting for the web browser is still shown as in progress when the settings are applied.
TEST_F(LyricsSettingsPageTest, LoginInProgressIsKeptWhenSettingsAreReloaded) {

  LyricsSettingsPage page(nullptr, Providers());
  page.Load();
  SelectProvider(page);
  LoginButton(page)->click();
  ASSERT_TRUE(ShowsLoginInProgress(page));

  page.SettingsReloaded();
  EXPECT_TRUE(ShowsLoginInProgress(page));
  EXPECT_FALSE(LoginButton(page)->isEnabledTo(&page));

}

}  // namespace
