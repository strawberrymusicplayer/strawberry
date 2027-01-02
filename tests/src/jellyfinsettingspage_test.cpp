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

#include "gtest_include.h"

#include <QApplication>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QString>
#include <QTest>
#include <QTimer>
#include <QUrl>
#include <QVariant>

#include "includes/shared_ptr.h"
#include "core/memorydatabase.h"
#include "core/taskmanager.h"
#include "core/urlhandlers.h"
#include "settings/settings.h"
#include "network/networkaccessmanager.h"
#include "covermanager/albumcoverloader.h"
#include "credentialsmanager/credentialsmanager.h"
#include "constants/jellyfinsettings.h"
#include "streaming/streamingservices.h"
#include "jellyfin/jellyfinservice.h"
#include "settings/jellyfinsettingspage.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

class JellyfinSettingsPageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    RemoveSettings();
    Settings s;
    s.beginGroup(CredentialsManager::kSettingsGroup);
    s.setValue(CredentialsManager::kBackend, CredentialsManager::BackendToString(CredentialsManager::BackendType::Settings));
    s.endGroup();
  }

  void TearDown() override { RemoveSettings(); }

  static void RemoveSettings() {
    Settings s;
    s.remove(QLatin1String(JellyfinSettings::kSettingsGroup));
    s.remove(QLatin1String(CredentialsManager::kSettingsGroup));
  }

  static QVariant SavedServerUrl() {
    Settings s;
    s.beginGroup(JellyfinSettings::kSettingsGroup);
    return s.value(JellyfinSettings::kUrl);
  }
};

// Regression test: an error message of the server with HTML tags was shown as HTML when the connection test failed, so parts of it could be missing or shown as links.
TEST_F(JellyfinSettingsPageTest, ConnectionTestErrorIsShownAsPlainText) {

  const SharedPtr<CredentialsManager> credentials_manager = make_shared<CredentialsManager>();
  const SharedPtr<JellyfinService> service = make_shared<JellyfinService>(make_shared<TaskManager>(), make_shared<MemoryDatabase>(nullptr), make_shared<NetworkAccessManager>(), credentials_manager, make_shared<UrlHandlers>(), make_shared<AlbumCoverLoader>(nullptr));
  const SharedPtr<StreamingServices> streaming_services = make_shared<StreamingServices>();
  streaming_services->AddService(service);

  JellyfinSettingsPage page(nullptr, streaming_services, credentials_manager);
  page.show();

  QString text;
  Qt::TextFormat text_format = Qt::AutoText;
  QTimer timer;
  QObject::connect(&timer, &QTimer::timeout, &timer, [&timer, &text, &text_format]() {
    const QMessageBox *messagebox = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
    if (!messagebox) return;
    timer.stop();
    text = messagebox->text();
    text_format = messagebox->textFormat();
    messagebox->button(QMessageBox::Ok)->click();
  });
  timer.start(10);

  const QString message = u"Wrong username <b>bob</b>, use <a href=\"https://example.com/\">this</a>"_s;
  Q_EMIT service->TestFailure(message);
  ASSERT_TRUE(QTest::qWaitFor([&text]() { return !text.isEmpty(); }, 5000));
  EXPECT_EQ(message, text);
  EXPECT_EQ(Qt::PlainText, text_format);

}

// Regression test: a server URL that can't be parsed, like an address without "http://", was saved as an empty URL, so the text was gone when the settings were opened again.
TEST_F(JellyfinSettingsPageTest, InvalidServerUrlIsKept) {

  constexpr char kInvalidUrl[] = "192.168.1.5:4533";

  const SharedPtr<CredentialsManager> credentials_manager = make_shared<CredentialsManager>();
  JellyfinSettingsPage page(nullptr, nullptr, credentials_manager);
  page.Load();
  QLineEdit *server_url = page.findChild<QLineEdit*>(u"server_url"_s);
  ASSERT_NE(nullptr, server_url);
  server_url->setText(QLatin1String(kInvalidUrl));
  page.Apply();
  page.Load();
  EXPECT_EQ(QLatin1String(kInvalidUrl), server_url->text());
  // The service doesn't use it.
  EXPECT_FALSE(SavedServerUrl().toUrl().isValid());

}

// Regression test: a server URL pasted with a space at the end was invalid, and saved as an empty URL.
TEST_F(JellyfinSettingsPageTest, SpacesAroundServerUrlAreRemoved) {

  const SharedPtr<CredentialsManager> credentials_manager = make_shared<CredentialsManager>();
  JellyfinSettingsPage page(nullptr, nullptr, credentials_manager);
  page.Load();
  QLineEdit *server_url = page.findChild<QLineEdit*>(u"server_url"_s);
  ASSERT_NE(nullptr, server_url);
  server_url->setText(u" https://server.example.com:4533 "_s);
  page.Apply();
  EXPECT_EQ(QUrl(u"https://server.example.com:4533"_s), SavedServerUrl().toUrl());
  page.Load();
  EXPECT_EQ(u"https://server.example.com:4533"_s, server_url->text());

}

}  // namespace
