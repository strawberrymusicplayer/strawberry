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

#include "gtest_include.h"

#include <functional>

#include <QList>
#include <QMap>
#include <QString>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QCheckBox>
#include <QLineEdit>
#include <QUrl>

#include "includes/scoped_ptr.h"
#include "includes/shared_ptr.h"
#include "settings/settings.h"
#include "credentialsmanager/credentialsmanager.h"
#include "credentialsmanager/credentialsbackendinterface.h"
#include "credentialsmanager/credentialsreply.h"
#include "credentialsmanager/credentialsresult.h"
#include "streaming/streamingservices.h"
#ifdef HAVE_SUBSONIC
#  include "constants/subsonicsettings.h"
#  include "settings/subsonicsettingspage.h"
#endif
#ifdef HAVE_JELLYFIN
#  include "constants/jellyfinsettings.h"
#  include "settings/jellyfinsettingspage.h"
#endif

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

using BackendType = CredentialsManager::BackendType;
using BackendStores = QMap<BackendType, QMap<QString, QString>>;
using PendingReads = QList<std::function<void()>>;

// Reads from KWallet are held until the test finishes them, like a keyring which shows a password prompt.
class FakeCredentialsBackend : public CredentialsBackendInterface {
 public:
  FakeCredentialsBackend(const BackendType backend_type, QMap<QString, QString> *passwords, PendingReads *pending_reads) : backend_type_(backend_type), passwords_(passwords), pending_reads_(pending_reads) {}

  QString name() const override { return CredentialsManager::BackendToString(backend_type_); }

  void CheckAvailable(const AvailableCallback &available_callback) override { available_callback(true); }

  void ReadPassword(const QString &service, const ResultCallback &callback) override {
    const CredentialsResult result = passwords_->contains(service) ? CredentialsResult::Success(passwords_->value(service)) : CredentialsResult::NotFound();
    if (backend_type_ == BackendType::KWallet) {
      pending_reads_->append([callback, result]() { callback(result); });
      return;
    }
    callback(result);
  }

  void SavePassword(const QString &service, const QString &password, const ResultCallback &callback) override {
    passwords_->insert(service, password);
    callback(CredentialsResult::Success());
  }

  void DeletePassword(const QString &service, const ResultCallback &callback) override {
    passwords_->remove(service);
    callback(CredentialsResult::Success());
  }

 private:
  const BackendType backend_type_;
  QMap<QString, QString> *passwords_;
  PendingReads *pending_reads_;
};

class TestCredentialsManager : public CredentialsManager {
 public:
  TestCredentialsManager(BackendStores *stores, PendingReads *pending_reads) : stores_(stores), pending_reads_(pending_reads) {}

 protected:
  QList<BackendType> AutoBackendTypes() const override { return QList<BackendType>() << BackendType::KWallet << BackendType::Settings; }

  ScopedPtr<CredentialsBackendInterface> CreateBackend(const BackendType backend_type) override {
    return ScopedPtr<CredentialsBackendInterface>(new FakeCredentialsBackend(backend_type, &(*stores_)[backend_type], pending_reads_));
  }

 private:
  BackendStores *stores_;
  PendingReads *pending_reads_;
};

void WaitFor(const std::function<bool()> &condition) {

  QElapsedTimer timer;
  timer.start();
  while (!condition() && timer.elapsed() < 5000) {
    QCoreApplication::processEvents();
  }

}

// Restores the organization name and removes the settings of the test, also when an assertion returns early.
class ScopedTestSettings {
 public:
  explicit ScopedTestSettings(const QString &settings_group) : settings_group_(settings_group), organization_name_(QCoreApplication::organizationName()) {

    QCoreApplication::setOrganizationName(u"Strawberry"_s);
    RemoveSettings();

  }

  ~ScopedTestSettings() {

    RemoveSettings();
    QCoreApplication::setOrganizationName(organization_name_);

  }

 private:
  void RemoveSettings() const {

    Settings s;
    s.remove(settings_group_);
    s.remove(QLatin1String(CredentialsManager::kSettingsGroup));

  }

  const QString settings_group_;
  const QString organization_name_;

  Q_DISABLE_COPY_MOVE(ScopedTestSettings)
};

enum class Scenario {
  BackendChanged,
  LoadedAgain,
  OtherPasswordInNewBackend,
  ServerChanged
};

// Selects the settings file while the page reads the password from KWallet, and finishes the read.
template<typename T>
void TestBackendSelectedWhileReading(const char *settings_group, const QString &service, const Scenario scenario) {

  const ScopedTestSettings scoped_test_settings{QLatin1String(settings_group)};
  {
    Settings s;
    s.beginGroup(settings_group);
    s.setValue("enabled", true);
    s.setValue("url", QUrl(u"https://localhost"_s));
    s.setValue("username", u"user"_s);
    s.endGroup();
  }
  CredentialsManager::SaveBackend(BackendType::KWallet);

  BackendStores stores;
  stores[BackendType::KWallet].insert(service, u"secret"_s);
  if (scenario == Scenario::OtherPasswordInNewBackend) {
    stores[BackendType::Settings].insert(service, u"other"_s);
  }
  PendingReads pending_reads;
  {
    const SharedPtr<CredentialsManager> credentials_manager = make_shared<TestCredentialsManager>(&stores, &pending_reads);
    T page(nullptr, make_shared<StreamingServices>(), credentials_manager);
    QLineEdit *lineedit_password = page.template findChild<QLineEdit*>(u"password"_s);
    QLineEdit *lineedit_server_url = page.template findChild<QLineEdit*>(u"server_url"_s);
    ASSERT_NE(nullptr, lineedit_password);
    ASSERT_NE(nullptr, lineedit_server_url);
    page.Load();
    WaitFor([&pending_reads]() { return !pending_reads.isEmpty(); });
    EXPECT_EQ(1, pending_reads.count());

    if (scenario == Scenario::ServerChanged) lineedit_server_url->setText(u"https://other.localhost"_s);
    CredentialsManager::SaveBackend(BackendType::Settings);
    page.Apply();
    credentials_manager->ReloadSettings();
    if (scenario == Scenario::LoadedAgain) page.Load();

    if (!pending_reads.isEmpty()) pending_reads.takeFirst()();
    if (scenario == Scenario::ServerChanged) {
      // The request made after the page read the password from the new backend is finished after it, then the page would have started saving the password.
      for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 20; ++j) QCoreApplication::processEvents();
        const CredentialsReplyPtr reply = credentials_manager->ReadPasswordAsync(service);
        WaitFor([&reply]() { return reply->finished(); });
        EXPECT_EQ(CredentialsResult::Status::NotFound, reply->result().status);
      }
      EXPECT_FALSE(stores[BackendType::Settings].contains(service));
      EXPECT_TRUE(lineedit_password->text().isEmpty());
    }
    else {
      const QString password = scenario == Scenario::OtherPasswordInNewBackend ? u"other"_s : u"secret"_s;
      WaitFor([&stores, &service, lineedit_password]() { return !lineedit_password->text().isEmpty() && stores[BackendType::Settings].contains(service); });
      EXPECT_EQ(password, stores[BackendType::Settings].value(service));
      EXPECT_EQ(password, lineedit_password->text());
    }
    for (int i = 0; i < 20; ++i) QCoreApplication::processEvents();
  }

}

}  // namespace

// The password was not saved in the newly selected backend when the backend was changed while the page was reading the password, since the password field was still empty when the settings were saved.
// It's only copied when no password is stored there, and the server was not changed.
#ifdef HAVE_SUBSONIC
TEST(PasswordSettingsPageTest, SubsonicPasswordCopiedToBackendSelectedWhileReading) {
  TestBackendSelectedWhileReading<SubsonicSettingsPage>(SubsonicSettings::kSettingsGroup, QLatin1String(SubsonicSettings::kCredentialsService), Scenario::BackendChanged);
}

TEST(PasswordSettingsPageTest, SubsonicPasswordCopiedToBackendSelectedWhileReadingWhenLoadedAgain) {
  TestBackendSelectedWhileReading<SubsonicSettingsPage>(SubsonicSettings::kSettingsGroup, QLatin1String(SubsonicSettings::kCredentialsService), Scenario::LoadedAgain);
}

TEST(PasswordSettingsPageTest, SubsonicOtherPasswordInBackendSelectedWhileReadingKept) {
  TestBackendSelectedWhileReading<SubsonicSettingsPage>(SubsonicSettings::kSettingsGroup, QLatin1String(SubsonicSettings::kCredentialsService), Scenario::OtherPasswordInNewBackend);
}

TEST(PasswordSettingsPageTest, SubsonicPasswordNotCopiedWhenServerChangedWhileReading) {
  TestBackendSelectedWhileReading<SubsonicSettingsPage>(SubsonicSettings::kSettingsGroup, QLatin1String(SubsonicSettings::kCredentialsService), Scenario::ServerChanged);
}
#endif

#ifdef HAVE_JELLYFIN
TEST(PasswordSettingsPageTest, JellyfinPasswordCopiedToBackendSelectedWhileReading) {
  TestBackendSelectedWhileReading<JellyfinSettingsPage>(JellyfinSettings::kSettingsGroup, QLatin1String(JellyfinSettings::kCredentialsService), Scenario::BackendChanged);
}

TEST(PasswordSettingsPageTest, JellyfinPasswordCopiedToBackendSelectedWhileReadingWhenLoadedAgain) {
  TestBackendSelectedWhileReading<JellyfinSettingsPage>(JellyfinSettings::kSettingsGroup, QLatin1String(JellyfinSettings::kCredentialsService), Scenario::LoadedAgain);
}

TEST(PasswordSettingsPageTest, JellyfinOtherPasswordInBackendSelectedWhileReadingKept) {
  TestBackendSelectedWhileReading<JellyfinSettingsPage>(JellyfinSettings::kSettingsGroup, QLatin1String(JellyfinSettings::kCredentialsService), Scenario::OtherPasswordInNewBackend);
}

TEST(PasswordSettingsPageTest, JellyfinPasswordNotCopiedWhenServerChangedWhileReading) {
  TestBackendSelectedWhileReading<JellyfinSettingsPage>(JellyfinSettings::kSettingsGroup, QLatin1String(JellyfinSettings::kCredentialsService), Scenario::ServerChanged);
}

// Regression test: the password read when Jellyfin was enabled was handled like it was read from the backend selected when the page was loaded, so it was saved again, which deleted the password from the settings file.
TEST(PasswordSettingsPageTest, JellyfinPasswordReadOnceWhenEnabledAfterBackendChanged) {

  const ScopedTestSettings scoped_test_settings{QLatin1String(JellyfinSettings::kSettingsGroup)};
  {
    Settings s;
    s.beginGroup(JellyfinSettings::kSettingsGroup);
    s.setValue(JellyfinSettings::kEnabled, false);
    s.setValue(JellyfinSettings::kUrl, QUrl(u"https://localhost"_s));
    s.setValue(JellyfinSettings::kUsername, u"user"_s);
    s.endGroup();
  }
  CredentialsManager::SaveBackend(BackendType::Settings);

  const QString service = QLatin1String(JellyfinSettings::kCredentialsService);
  BackendStores stores;
  stores[BackendType::KWallet].insert(service, u"secret"_s);
  stores[BackendType::Settings].insert(service, u"old"_s);
  PendingReads pending_reads;
  {
    const SharedPtr<CredentialsManager> credentials_manager = make_shared<TestCredentialsManager>(&stores, &pending_reads);
    JellyfinSettingsPage page(nullptr, make_shared<StreamingServices>(), credentials_manager);
    QLineEdit *lineedit_password = page.findChild<QLineEdit*>(u"password"_s);
    QCheckBox *checkbox_enable = page.findChild<QCheckBox*>(u"enable"_s);
    ASSERT_NE(nullptr, lineedit_password);
    ASSERT_NE(nullptr, checkbox_enable);
    page.Load();
    CredentialsManager::SaveBackend(BackendType::KWallet);
    page.Apply();

    checkbox_enable->setChecked(true);
    WaitFor([&pending_reads]() { return !pending_reads.isEmpty(); });
    ASSERT_EQ(1, pending_reads.count());
    pending_reads.takeFirst()();
    WaitFor([lineedit_password, &pending_reads]() { return !lineedit_password->text().isEmpty() || !pending_reads.isEmpty(); });
    EXPECT_EQ(u"secret"_s, lineedit_password->text());
    EXPECT_TRUE(pending_reads.isEmpty());
    EXPECT_FALSE(page.IsChanged());
    // The password is not saved, which would delete the password from the settings file.
    for (int i = 0; i < 50; ++i) QCoreApplication::processEvents();
    EXPECT_EQ(u"old"_s, stores[BackendType::Settings].value(service));
  }

}
#endif
