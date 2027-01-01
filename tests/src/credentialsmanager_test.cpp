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

#include "gtest_include.h"

#include <functional>

#include <QList>
#include <QMap>
#include <QString>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QByteArray>

#include "includes/scoped_ptr.h"
#include "settings/settings.h"
#include "credentialsmanager/credentialsmanager.h"
#include "credentialsmanager/credentialsbackendinterface.h"
#include "credentialsmanager/credentialsreply.h"
#include "credentialsmanager/credentialsresult.h"
#include "credentialsmanager/credentialsbackendsettings.h"

using namespace Qt::Literals::StringLiterals;

namespace {

using BackendType = CredentialsManager::BackendType;

// The passwords stored in each fake backend, kept between credentials managers, like a system keyring.
using BackendStores = QMap<BackendType, QMap<QString, QString>>;

// Saves which are held until the test finishes them, like a keyring which shows a password prompt.
using PendingWrites = QList<std::function<void()>>;

class FakeCredentialsBackend : public CredentialsBackendInterface {
 public:
  FakeCredentialsBackend(const BackendType backend_type, const bool available, const bool writes_fail, QMap<QString, QString> *passwords, PendingWrites *pending_writes = nullptr, const bool reads_fail = false, const QList<BackendType> *save_failing_backend_types = nullptr, std::function<void()> *check_available_hook = nullptr, const bool deletes_return_error = false) : backend_type_(backend_type), available_(available), writes_fail_(writes_fail), passwords_(passwords), pending_writes_(pending_writes), reads_fail_(reads_fail), save_failing_backend_types_(save_failing_backend_types), check_available_hook_(check_available_hook), deletes_return_error_(deletes_return_error) {}

  QString name() const override { return CredentialsManager::BackendToString(backend_type_); }

  void CheckAvailable(const AvailableCallback &available_callback) override {
    if (check_available_hook_ && *check_available_hook_) {
      const std::function<void()> hook = *check_available_hook_;
      *check_available_hook_ = nullptr;
      hook();
    }
    available_callback(available_);
  }

  void ReadPassword(const QString &service, const ResultCallback &callback) override {
    if (reads_fail_) {
      callback(CredentialsResult::Error(u"Read failed."_s));
      return;
    }
    callback(passwords_->contains(service) ? CredentialsResult::Success(passwords_->value(service)) : CredentialsResult::NotFound());
  }

  void SavePassword(const QString &service, const QString &password, const ResultCallback &callback) override {
    if (writes_fail_ || (save_failing_backend_types_ && save_failing_backend_types_->contains(backend_type_))) {
      callback(CredentialsResult::Error(u"Save failed."_s));
      return;
    }
    if (pending_writes_) {
      pending_writes_->append([this, service, password, callback]() {
        passwords_->insert(service, password);
        callback(CredentialsResult::Success());
      });
      return;
    }
    passwords_->insert(service, password);
    callback(CredentialsResult::Success());
  }

  void DeletePassword(const QString &service, const ResultCallback &callback) override {
    if (writes_fail_) {
      callback(CredentialsResult::Error(u"Delete failed."_s));
      return;
    }
    if (pending_writes_) {
      pending_writes_->append([this, service, callback]() {
        passwords_->remove(service);
        callback(deletes_return_error_ ? CredentialsResult::Error(u"Delete failed."_s) : CredentialsResult::Success());
      });
      return;
    }
    passwords_->remove(service);
    callback(CredentialsResult::Success());
  }

 private:
  const BackendType backend_type_;
  const bool available_;
  const bool writes_fail_;
  QMap<QString, QString> *passwords_;
  PendingWrites *pending_writes_;
  const bool reads_fail_;
  const QList<BackendType> *save_failing_backend_types_;
  std::function<void()> *check_available_hook_;
  const bool deletes_return_error_;
};

// Detects the fake backends in the given order, like the desktop decides the order of the real backends.
class TestCredentialsManager : public CredentialsManager {
 public:
  TestCredentialsManager(const QList<BackendType> &auto_backend_types, const QList<BackendType> &unavailable_backend_types, BackendStores *stores, const QList<BackendType> &write_failing_backend_types = QList<BackendType>()) : auto_backend_types_(auto_backend_types), unavailable_backend_types_(unavailable_backend_types), write_failing_backend_types_(write_failing_backend_types), stores_(stores) {}

 protected:
  QList<BackendType> AutoBackendTypes() const override { return auto_backend_types_; }

  ScopedPtr<CredentialsBackendInterface> CreateBackend(const BackendType backend_type) override {
    if (unsupported_backend_types_.contains(backend_type)) return nullptr;
    return ScopedPtr<CredentialsBackendInterface>(new FakeCredentialsBackend(backend_type, !unavailable_backend_types_.contains(backend_type), write_failing_backend_types_.contains(backend_type), &(*stores_)[backend_type], backend_type == pending_writes_backend_type_ ? pending_writes_ : nullptr, read_failing_backend_types_.contains(backend_type), &save_failing_backend_types_, &check_available_hook_, delete_error_backend_types_.contains(backend_type)));
  }

 public:
  // The availability is checked when a backend is created, like a keyring daemon which is started later.
  void SetUnavailableBackendTypes(const QList<BackendType> &unavailable_backend_types) { unavailable_backend_types_ = unavailable_backend_types; }
  // Like a backend which Strawberry is not built with.
  void SetUnsupportedBackendTypes(const QList<BackendType> &unsupported_backend_types) { unsupported_backend_types_ = unsupported_backend_types; }
  // Like a backend which can't read the passwords, for example a settings file which can't be read.
  void SetReadFailingBackendTypes(const QList<BackendType> &read_failing_backend_types) { read_failing_backend_types_ = read_failing_backend_types; }
  // Saves fail from now on, also in backends which were already created, like a settings file which became read-only.
  void SetSaveFailingBackendTypes(const QList<BackendType> &save_failing_backend_types) { save_failing_backend_types_ = save_failing_backend_types; }
  // Held deletes delete the password, but return an error, like a settings file which is written when a system settings file can't be read.
  void SetDeleteErrorBackendTypes(const QList<BackendType> &delete_error_backend_types) { delete_error_backend_types_ = delete_error_backend_types; }
  // Runs once when the availability of the next backend is checked, before the result is returned, like the settings being changed while a keyring is started.
  void SetCheckAvailableHook(const std::function<void()> &check_available_hook) { check_available_hook_ = check_available_hook; }
  // Saves to the backend are held in pending_writes until the test runs them.
  void SetPendingWrites(const BackendType backend_type, PendingWrites *pending_writes) {
    pending_writes_backend_type_ = backend_type;
    pending_writes_ = pending_writes;
  }

 private:
  const QList<BackendType> auto_backend_types_;
  QList<BackendType> unavailable_backend_types_;
  QList<BackendType> unsupported_backend_types_;
  QList<BackendType> read_failing_backend_types_;
  QList<BackendType> save_failing_backend_types_;
  QList<BackendType> delete_error_backend_types_;
  std::function<void()> check_available_hook_;
  BackendType pending_writes_backend_type_ = BackendType::Auto;
  PendingWrites *pending_writes_ = nullptr;
  const QList<BackendType> write_failing_backend_types_;
  BackendStores *stores_;
};

class CredentialsManagerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // Settings without an organization name always have an access error, which makes remembering the backend before moving a password from the settings file fail.
    organization_name_ = QCoreApplication::organizationName();
    QCoreApplication::setOrganizationName(u"Strawberry"_s);
    Settings s;
    s.remove(QLatin1String(CredentialsManager::kSettingsGroup));
  }

  void TearDown() override {
    QCoreApplication::setOrganizationName(organization_name_);
  }

  static bool WaitForReply(const CredentialsReplyPtr &reply) {
    QElapsedTimer timer;
    timer.start();
    while (!reply->finished() && timer.elapsed() < 5000) {
      QCoreApplication::processEvents();
    }
    return reply->finished();
  }

  static QString SettingsValue(const char *key) {
    Settings s;
    s.beginGroup(CredentialsManager::kSettingsGroup);
    const QString value = s.value(key).toString();
    s.endGroup();
    return value;
  }

  static bool SettingsFileContains(const QByteArray &text) {
    QFile file(Settings().fileName());
    if (!file.open(QIODevice::ReadOnly)) return false;
    return file.readAll().contains(text);
  }

  static void SetSettingsValue(const char *key, const QString &value) {
    Settings s;
    s.beginGroup(CredentialsManager::kSettingsGroup);
    s.setValue(key, value);
    s.endGroup();
  }

  BackendStores stores_;
  QString organization_name_;
};

// In Auto mode, a different backend can be detected on a later start, for example when the desktop is not detected, the passwords must still be read from the backend which stored them.
TEST_F(CredentialsManagerTest, PasswordReadFromBackendWhichStoredItWhenAnotherIsDetected) {

  {
    TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::LibSecret << BackendType::Settings, QList<BackendType>(), &stores_);
    const CredentialsReplyPtr reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"secret"_s);
    ASSERT_TRUE(WaitForReply(reply));
    ASSERT_TRUE(reply->success());
  }
  EXPECT_EQ(u"secret"_s, stores_[BackendType::KWallet].value(u"subsonic"_s));
  EXPECT_EQ(u"kwallet"_s, SettingsValue(CredentialsManager::kAutoBackend));

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::LibSecret << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
  const CredentialsReplyPtr reply = credentials_manager.ReadPasswordAsync(u"subsonic"_s);
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_TRUE(reply->success());
  EXPECT_EQ(u"secret"_s, reply->password());

}

// Reading doesn't decide the backend, since nothing is stored yet, so a backend detected later is used.
TEST_F(CredentialsManagerTest, BackendNotRememberedWhenOnlyReading) {

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
  const CredentialsReplyPtr reply = credentials_manager.ReadPasswordAsync(u"subsonic"_s);
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_EQ(CredentialsResult::Status::NotFound, reply->result().status);
  EXPECT_TRUE(SettingsValue(CredentialsManager::kAutoBackend).isEmpty());

}

// When the backend which stored the passwords is not available, another backend is used for reading, and the remembered backend is kept, since it's usually only temporarily unavailable.
// Saving fails, since a password saved in another backend would be hidden by the password in the remembered backend when it's available again.
TEST_F(CredentialsManagerTest, UnavailableRememberedBackendKept) {

  SetSettingsValue(CredentialsManager::kAutoBackend, u"kwallet"_s);
  stores_[BackendType::LibSecret].insert(u"subsonic"_s, u"secret"_s);

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::LibSecret << BackendType::KWallet << BackendType::Settings, QList<BackendType>() << BackendType::KWallet, &stores_);
  const CredentialsReplyPtr read_reply = credentials_manager.ReadPasswordAsync(u"subsonic"_s);
  ASSERT_TRUE(WaitForReply(read_reply));
  ASSERT_TRUE(read_reply->success());
  EXPECT_EQ(u"secret"_s, read_reply->password());
  EXPECT_EQ(u"kwallet"_s, SettingsValue(CredentialsManager::kAutoBackend));

  const CredentialsReplyPtr save_reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"new"_s);
  ASSERT_TRUE(WaitForReply(save_reply));
  EXPECT_EQ(CredentialsResult::Status::Error, save_reply->result().status);
  EXPECT_EQ(u"secret"_s, stores_[BackendType::LibSecret].value(u"subsonic"_s));
  EXPECT_FALSE(stores_[BackendType::KWallet].contains(u"subsonic"_s));
  EXPECT_EQ(u"kwallet"_s, SettingsValue(CredentialsManager::kAutoBackend));

}

// Deleting fails while the remembered backend is not available, since the password in it would be returned again when it's available.
TEST_F(CredentialsManagerTest, DeleteFailsWhileRememberedBackendUnavailable) {

  SetSettingsValue(CredentialsManager::kAutoBackend, u"kwallet"_s);
  stores_[BackendType::KWallet].insert(u"subsonic"_s, u"secret"_s);

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::LibSecret << BackendType::KWallet << BackendType::Settings, QList<BackendType>() << BackendType::KWallet, &stores_);
  const CredentialsReplyPtr reply = credentials_manager.DeletePasswordAsync(u"subsonic"_s);
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_EQ(CredentialsResult::Status::Error, reply->result().status);
  EXPECT_EQ(u"secret"_s, stores_[BackendType::KWallet].value(u"subsonic"_s));

}

// A remembered backend which is not supported, for example when Strawberry was built without it, is kept like an unavailable backend, since the passwords are stored there.
TEST_F(CredentialsManagerTest, UnsupportedRememberedBackendKept) {

  SetSettingsValue(CredentialsManager::kAutoBackend, u"kwallet"_s);
  stores_[BackendType::KWallet].insert(u"subsonic"_s, u"secret"_s);

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::LibSecret << BackendType::Settings, QList<BackendType>(), &stores_);
  credentials_manager.SetUnsupportedBackendTypes(QList<BackendType>() << BackendType::KWallet);

  const CredentialsReplyPtr save_reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"new"_s);
  ASSERT_TRUE(WaitForReply(save_reply));
  EXPECT_EQ(CredentialsResult::Status::Error, save_reply->result().status);
  EXPECT_FALSE(stores_[BackendType::LibSecret].contains(u"subsonic"_s));

  const CredentialsReplyPtr delete_reply = credentials_manager.DeletePasswordAsync(u"subsonic"_s);
  ASSERT_TRUE(WaitForReply(delete_reply));
  EXPECT_EQ(CredentialsResult::Status::Error, delete_reply->result().status);

  EXPECT_EQ(u"secret"_s, stores_[BackendType::KWallet].value(u"subsonic"_s));
  EXPECT_EQ(u"kwallet"_s, SettingsValue(CredentialsManager::kAutoBackend));

}

// When the remembered backend is not available, another backend can be selected in the settings, then passwords can be saved again.
TEST_F(CredentialsManagerTest, PasswordSavedAfterSelectingBackendWhenRememberedBackendUnavailable) {

  SetSettingsValue(CredentialsManager::kAutoBackend, u"kwallet"_s);

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::LibSecret << BackendType::KWallet << BackendType::Settings, QList<BackendType>() << BackendType::KWallet, &stores_);
  const CredentialsReplyPtr failed_reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"secret"_s);
  ASSERT_TRUE(WaitForReply(failed_reply));
  ASSERT_EQ(CredentialsResult::Status::Error, failed_reply->result().status);

  CredentialsManager::SaveBackend(BackendType::LibSecret);
  credentials_manager.ReloadSettings();

  const CredentialsReplyPtr reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"secret"_s);
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_TRUE(reply->success());
  EXPECT_EQ(u"secret"_s, stores_[BackendType::LibSecret].value(u"subsonic"_s));

}

// Regression test: when Auto was selected after a backend which is not supported, that backend was remembered, so passwords could not be saved.
TEST_F(CredentialsManagerTest, SelectingAutoAfterUnsupportedBackendDetectsBackend) {

  SetSettingsValue(CredentialsManager::kBackend, u"kwallet"_s);

  CredentialsManager::SaveBackend(BackendType::Auto);
  EXPECT_EQ(u"auto"_s, SettingsValue(CredentialsManager::kBackend));
  EXPECT_TRUE(SettingsValue(CredentialsManager::kAutoBackend).isEmpty());

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::LibSecret << BackendType::Settings, QList<BackendType>(), &stores_);
  credentials_manager.SetUnsupportedBackendTypes(QList<BackendType>() << BackendType::KWallet);
  const CredentialsReplyPtr reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"secret"_s);
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_TRUE(reply->success());
  EXPECT_EQ(u"secret"_s, stores_[BackendType::LibSecret].value(u"subsonic"_s));

}

// Regression test: when Auto was selected after a backend which was not available, and the password was saved in the settings file instead, that backend was remembered, so passwords could not be saved.
TEST_F(CredentialsManagerTest, SelectingAutoAfterFallbackToSettingsUsesSettings) {

  SetSettingsValue(CredentialsManager::kBackend, u"kwallet"_s);

  {
    TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>() << BackendType::KWallet, &stores_);
    const CredentialsReplyPtr reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"secret"_s);
    ASSERT_TRUE(WaitForReply(reply));
    ASSERT_TRUE(reply->success());
    ASSERT_EQ(u"secret"_s, stores_[BackendType::Settings].value(u"subsonic"_s));
  }

  CredentialsManager::SaveBackend(BackendType::Auto);
  EXPECT_TRUE(SettingsValue(CredentialsManager::kAutoBackend).isEmpty());

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>() << BackendType::KWallet, &stores_);
  const CredentialsReplyPtr reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"new"_s);
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_TRUE(reply->success());
  EXPECT_EQ(u"new"_s, stores_[BackendType::Settings].value(u"subsonic"_s));

}

// Regression test: when Auto was selected after a backend which was not available, that backend was remembered instead of the backend which stored the passwords, so passwords could not be saved.
TEST_F(CredentialsManagerTest, SelectingAutoRemembersBackendWhichStoredPasswords) {

  SetSettingsValue(CredentialsManager::kBackend, u"kwallet"_s);

  {
    TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::LibSecret << BackendType::Settings, QList<BackendType>() << BackendType::KWallet, &stores_);
    const CredentialsReplyPtr reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"secret"_s);
    ASSERT_TRUE(WaitForReply(reply));
    ASSERT_TRUE(reply->success());
    ASSERT_EQ(u"secret"_s, stores_[BackendType::LibSecret].value(u"subsonic"_s));
  }

  CredentialsManager::SaveBackend(BackendType::Auto);
  EXPECT_EQ(u"libsecret"_s, SettingsValue(CredentialsManager::kAutoBackend));

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::LibSecret << BackendType::Settings, QList<BackendType>() << BackendType::KWallet, &stores_);
  const CredentialsReplyPtr reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"new"_s);
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_TRUE(reply->success());
  EXPECT_EQ(u"new"_s, stores_[BackendType::LibSecret].value(u"subsonic"_s));

}

// Regression test: a save which finished after another backend was selected replaced the backend selected since as the remembered backend.
TEST_F(CredentialsManagerTest, BackendSelectedWhileSaveIsRunningIsKept) {

  PendingWrites pending_writes;
  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::LibSecret << BackendType::Settings, QList<BackendType>(), &stores_);
  credentials_manager.SetPendingWrites(BackendType::KWallet, &pending_writes);

  const CredentialsReplyPtr reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"secret"_s);
  QElapsedTimer timer;
  timer.start();
  while (pending_writes.isEmpty() && timer.elapsed() < 5000) {
    QCoreApplication::processEvents();
  }
  ASSERT_EQ(1, pending_writes.count());

  // libsecret is selected, which is remembered, then Auto, while the save is running.
  SetSettingsValue(CredentialsManager::kBackend, u"libsecret"_s);
  SetSettingsValue(CredentialsManager::kAutoBackend, u"libsecret"_s);
  CredentialsManager::SaveBackend(BackendType::Auto);
  credentials_manager.ReloadSettings();
  QCoreApplication::processEvents();

  pending_writes.takeFirst()();
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_TRUE(reply->success());
  EXPECT_EQ(u"libsecret"_s, SettingsValue(CredentialsManager::kAutoBackend));

}

// Regression test: a password moved from the settings file was deleted there, also when another backend was selected while it was saved to the backend which isn't used anymore.
TEST_F(CredentialsManagerTest, PasswordKeptInSettingsWhenBackendSelectedWhileMoving) {

  stores_[BackendType::Settings].insert(u"subsonic"_s, u"secret"_s);

  PendingWrites pending_writes;
  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::LibSecret << BackendType::Settings, QList<BackendType>(), &stores_);
  credentials_manager.SetPendingWrites(BackendType::KWallet, &pending_writes);

  const CredentialsReplyPtr reply = credentials_manager.ReadPasswordAsync(u"subsonic"_s);
  QElapsedTimer timer;
  timer.start();
  while (pending_writes.isEmpty() && timer.elapsed() < 5000) {
    QCoreApplication::processEvents();
  }
  ASSERT_EQ(1, pending_writes.count());

  CredentialsManager::SaveBackend(BackendType::LibSecret);
  credentials_manager.ReloadSettings();
  QCoreApplication::processEvents();

  pending_writes.takeFirst()();
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_TRUE(reply->success());
  EXPECT_EQ(u"secret"_s, reply->password());
  EXPECT_EQ(u"secret"_s, stores_[BackendType::Settings].value(u"subsonic"_s));
  EXPECT_TRUE(SettingsValue(CredentialsManager::kAutoBackend).isEmpty());

}

// Regression test: a password moved from the settings file was deleted there, also when the settings file was selected while it was deleted.
TEST_F(CredentialsManagerTest, PasswordSavedInSettingsAgainWhenSettingsSelectedWhileDeleting) {

  stores_[BackendType::Settings].insert(u"subsonic"_s, u"secret"_s);

  PendingWrites pending_writes;
  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
  credentials_manager.SetPendingWrites(BackendType::Settings, &pending_writes);

  const CredentialsReplyPtr reply = credentials_manager.ReadPasswordAsync(u"subsonic"_s);
  QElapsedTimer timer;
  timer.start();
  while (pending_writes.isEmpty() && timer.elapsed() < 5000) {
    QCoreApplication::processEvents();
  }
  ASSERT_EQ(1, pending_writes.count());
  ASSERT_EQ(u"secret"_s, stores_[BackendType::KWallet].value(u"subsonic"_s));

  CredentialsManager::SaveBackend(BackendType::Settings);
  credentials_manager.ReloadSettings();
  QCoreApplication::processEvents();

  // The password is deleted from the settings file, then saved there again.
  while (!reply->finished() && timer.elapsed() < 5000) {
    if (!pending_writes.isEmpty()) pending_writes.takeFirst()();
    QCoreApplication::processEvents();
  }
  ASSERT_TRUE(reply->finished());
  EXPECT_TRUE(reply->success());
  EXPECT_EQ(u"secret"_s, reply->password());
  EXPECT_EQ(u"secret"_s, stores_[BackendType::Settings].value(u"subsonic"_s));

}

// Regression test: a password deleted from the settings file was not saved there again when deleting it returned an error, also when the settings file was selected while it was deleted.
TEST_F(CredentialsManagerTest, PasswordSavedInSettingsAgainWhenDeletingReturnsError) {

  stores_[BackendType::Settings].insert(u"subsonic"_s, u"secret"_s);

  PendingWrites pending_writes;
  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
  credentials_manager.SetPendingWrites(BackendType::Settings, &pending_writes);
  credentials_manager.SetDeleteErrorBackendTypes(QList<BackendType>() << BackendType::Settings);

  const CredentialsReplyPtr reply = credentials_manager.ReadPasswordAsync(u"subsonic"_s);
  QElapsedTimer timer;
  timer.start();
  while (pending_writes.isEmpty() && timer.elapsed() < 5000) {
    QCoreApplication::processEvents();
  }
  ASSERT_EQ(1, pending_writes.count());

  CredentialsManager::SaveBackend(BackendType::Settings);

  while (!reply->finished() && timer.elapsed() < 5000) {
    if (!pending_writes.isEmpty()) pending_writes.takeFirst()();
    QCoreApplication::processEvents();
  }
  ASSERT_TRUE(reply->finished());
  EXPECT_TRUE(reply->success());
  EXPECT_EQ(u"secret"_s, reply->password());
  EXPECT_EQ(u"secret"_s, stores_[BackendType::Settings].value(u"subsonic"_s));

}

// Regression test: an old password deleted from the settings file after a save was not saved there again when deleting it returned an error, also when the settings file was selected while it was deleted.
TEST_F(CredentialsManagerTest, OldPasswordSavedInSettingsAgainWhenDeletingAfterSaveReturnsError) {

  stores_[BackendType::Settings].insert(u"subsonic"_s, u"old"_s);

  PendingWrites pending_writes;
  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
  credentials_manager.SetPendingWrites(BackendType::Settings, &pending_writes);
  credentials_manager.SetDeleteErrorBackendTypes(QList<BackendType>() << BackendType::Settings);

  const CredentialsReplyPtr reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"new"_s);
  QElapsedTimer timer;
  timer.start();
  while (pending_writes.isEmpty() && timer.elapsed() < 5000) {
    QCoreApplication::processEvents();
  }
  ASSERT_EQ(1, pending_writes.count());

  CredentialsManager::SaveBackend(BackendType::Settings);

  while (!reply->finished() && timer.elapsed() < 5000) {
    if (!pending_writes.isEmpty()) pending_writes.takeFirst()();
    QCoreApplication::processEvents();
  }
  ASSERT_TRUE(reply->finished());
  // The save still fails, so the settings pages save the password again.
  EXPECT_FALSE(reply->success());
  EXPECT_EQ(u"old"_s, stores_[BackendType::Settings].value(u"subsonic"_s));

}

// Runs the request until a write to the settings file is held, selects the settings file without reloading the settings, and finishes the request.
// Regression test helper: the password deleted from the settings file was not saved there again when the settings file was selected before the reload of the settings ran.
template<typename T>
QString SettingsPasswordAfterSelectingSettingsBeforeReload(BackendStores *stores, T start_request) {

  PendingWrites pending_writes;
  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), stores);
  credentials_manager.SetPendingWrites(BackendType::Settings, &pending_writes);

  const CredentialsReplyPtr reply = start_request(&credentials_manager);
  QElapsedTimer timer;
  timer.start();
  while (pending_writes.isEmpty() && timer.elapsed() < 5000) {
    QCoreApplication::processEvents();
  }
  EXPECT_EQ(1, pending_writes.count());
  if (pending_writes.count() != 1) return QString();

  // The delete finishes before the queued reload of the settings runs.
  CredentialsManager::SaveBackend(BackendType::Settings);
  pending_writes.takeFirst()();
  credentials_manager.ReloadSettings();

  while (!reply->finished() && timer.elapsed() < 5000) {
    if (!pending_writes.isEmpty()) pending_writes.takeFirst()();
    QCoreApplication::processEvents();
  }
  EXPECT_TRUE(reply->finished());
  EXPECT_TRUE(reply->success());

  return (*stores)[BackendType::Settings].value(u"subsonic"_s);

}

TEST_F(CredentialsManagerTest, PasswordSavedInSettingsAgainWhenSettingsSelectedBeforeReloadWhileMoving) {

  stores_[BackendType::Settings].insert(u"subsonic"_s, u"secret"_s);
  EXPECT_EQ(u"secret"_s, SettingsPasswordAfterSelectingSettingsBeforeReload(&stores_, [](CredentialsManager *credentials_manager) { return credentials_manager->ReadPasswordAsync(u"subsonic"_s); }));

}

// Regression test: a deleted password was saved in the settings file again when the settings file was selected while it was deleted there, so the deleted password was used.
TEST_F(CredentialsManagerTest, DeletedPasswordNotSavedInSettingsAgainWhenSettingsSelectedBeforeReload) {

  stores_[BackendType::KWallet].insert(u"subsonic"_s, u"secret"_s);
  stores_[BackendType::Settings].insert(u"subsonic"_s, u"secret"_s);
  SettingsPasswordAfterSelectingSettingsBeforeReload(&stores_, [](CredentialsManager *credentials_manager) { return credentials_manager->DeletePasswordAsync(u"subsonic"_s); });
  EXPECT_FALSE(stores_[BackendType::Settings].contains(u"subsonic"_s));
  EXPECT_FALSE(stores_[BackendType::KWallet].contains(u"subsonic"_s));

}

// A password deleted in a backend which is not used anymore is also deleted from the settings file, since it's deleted from all backends.
TEST_F(CredentialsManagerTest, PasswordDeletedFromSettingsWhenSettingsSelectedWhileDeleting) {

  stores_[BackendType::KWallet].insert(u"subsonic"_s, u"secret"_s);
  stores_[BackendType::Settings].insert(u"subsonic"_s, u"secret"_s);

  PendingWrites pending_writes;
  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
  credentials_manager.SetPendingWrites(BackendType::KWallet, &pending_writes);

  const CredentialsReplyPtr reply = credentials_manager.DeletePasswordAsync(u"subsonic"_s);
  QElapsedTimer timer;
  timer.start();
  while (pending_writes.isEmpty() && timer.elapsed() < 5000) {
    QCoreApplication::processEvents();
  }
  ASSERT_EQ(1, pending_writes.count());

  CredentialsManager::SaveBackend(BackendType::Settings);
  credentials_manager.ReloadSettings();
  QCoreApplication::processEvents();

  pending_writes.takeFirst()();
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_TRUE(reply->success());
  EXPECT_FALSE(stores_[BackendType::Settings].contains(u"subsonic"_s));

}

TEST_F(CredentialsManagerTest, PasswordSavedInSettingsAgainWhenSettingsSelectedBeforeReloadWhileDeletingAfterSave) {

  stores_[BackendType::Settings].insert(u"subsonic"_s, u"old"_s);
  EXPECT_EQ(u"old"_s, SettingsPasswordAfterSelectingSettingsBeforeReload(&stores_, [](CredentialsManager *credentials_manager) { return credentials_manager->SavePasswordAsync(u"subsonic"_s, u"new"_s); }));

}

// Regression test: a password saved by a settings page after the backend was changed, but before the settings were reloaded, was saved to the previous backend.
TEST_F(CredentialsManagerTest, PasswordSavedToBackendSelectedBeforeSettingsReloaded) {

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::LibSecret << BackendType::Settings, QList<BackendType>(), &stores_);
  const CredentialsReplyPtr read_reply = credentials_manager.ReadPasswordAsync(u"subsonic"_s);
  ASSERT_TRUE(WaitForReply(read_reply));

  CredentialsManager::SaveBackend(BackendType::LibSecret);
  const CredentialsReplyPtr reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"secret"_s);
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_TRUE(reply->success());
  EXPECT_EQ(u"secret"_s, stores_[BackendType::LibSecret].value(u"subsonic"_s));
  EXPECT_FALSE(stores_[BackendType::KWallet].contains(u"subsonic"_s));

}

// The settings file is used in Auto mode anyway, so the remembered backend is kept.
TEST_F(CredentialsManagerTest, SelectingAutoAfterSettingsKeepsRememberedBackend) {

  SetSettingsValue(CredentialsManager::kAutoBackend, u"kwallet"_s);
  SetSettingsValue(CredentialsManager::kBackend, u"settings"_s);

  CredentialsManager::SaveBackend(BackendType::Auto);

  EXPECT_EQ(u"auto"_s, SettingsValue(CredentialsManager::kBackend));
  EXPECT_EQ(u"kwallet"_s, SettingsValue(CredentialsManager::kAutoBackend));

}

// The remembered backend is used when it's available later, like a keyring daemon which is started after Strawberry.
TEST_F(CredentialsManagerTest, RememberedBackendUsedWhenAvailableLater) {

  SetSettingsValue(CredentialsManager::kAutoBackend, u"kwallet"_s);
  stores_[BackendType::KWallet].insert(u"subsonic"_s, u"secret"_s);

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::LibSecret << BackendType::KWallet << BackendType::Settings, QList<BackendType>() << BackendType::KWallet, &stores_);
  const CredentialsReplyPtr read_reply = credentials_manager.ReadPasswordAsync(u"subsonic"_s);
  ASSERT_TRUE(WaitForReply(read_reply));
  EXPECT_EQ(CredentialsResult::Status::NotFound, read_reply->result().status);

  credentials_manager.SetUnavailableBackendTypes(QList<BackendType>());

  const CredentialsReplyPtr read_available_reply = credentials_manager.ReadPasswordAsync(u"subsonic"_s);
  ASSERT_TRUE(WaitForReply(read_available_reply));
  ASSERT_TRUE(read_available_reply->success());
  EXPECT_EQ(u"secret"_s, read_available_reply->password());

  const CredentialsReplyPtr save_reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"new"_s);
  ASSERT_TRUE(WaitForReply(save_reply));
  ASSERT_TRUE(save_reply->success());
  EXPECT_EQ(u"new"_s, stores_[BackendType::KWallet].value(u"subsonic"_s));
  EXPECT_FALSE(stores_[BackendType::LibSecret].contains(u"subsonic"_s));
  EXPECT_EQ(u"kwallet"_s, SettingsValue(CredentialsManager::kAutoBackend));

}

// A password in the settings file is not moved to a backend which is only used because the remembered backend is not available.
TEST_F(CredentialsManagerTest, PasswordNotMovedFromSettingsWhenRememberedBackendUnavailable) {

  SetSettingsValue(CredentialsManager::kAutoBackend, u"kwallet"_s);
  stores_[BackendType::Settings].insert(u"subsonic"_s, u"secret"_s);

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::LibSecret << BackendType::KWallet << BackendType::Settings, QList<BackendType>() << BackendType::KWallet, &stores_);
  const CredentialsReplyPtr reply = credentials_manager.ReadPasswordAsync(u"subsonic"_s);
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_TRUE(reply->success());
  EXPECT_EQ(u"secret"_s, reply->password());
  EXPECT_EQ(u"secret"_s, stores_[BackendType::Settings].value(u"subsonic"_s));
  EXPECT_FALSE(stores_[BackendType::LibSecret].contains(u"subsonic"_s));

}

// A backend selected in the settings is used, and remembered for Auto mode when it stores a password.
TEST_F(CredentialsManagerTest, SelectedBackendRemembered) {

  SetSettingsValue(CredentialsManager::kBackend, u"libsecret"_s);
  SetSettingsValue(CredentialsManager::kAutoBackend, u"kwallet"_s);

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::LibSecret << BackendType::Settings, QList<BackendType>(), &stores_);
  const CredentialsReplyPtr reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"secret"_s);
  ASSERT_TRUE(WaitForReply(reply));
  ASSERT_TRUE(reply->success());
  EXPECT_EQ(u"secret"_s, stores_[BackendType::LibSecret].value(u"subsonic"_s));
  EXPECT_FALSE(stores_[BackendType::KWallet].contains(u"subsonic"_s));
  EXPECT_EQ(u"libsecret"_s, SettingsValue(CredentialsManager::kAutoBackend));

}

// Passwords stored before the backend was remembered are only read at startup, so reading a password remembers the backend too.
TEST_F(CredentialsManagerTest, SuccessfulReadRemembersBackend) {

  stores_[BackendType::KWallet].insert(u"subsonic"_s, u"secret"_s);

  {
    TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::LibSecret << BackendType::Settings, QList<BackendType>(), &stores_);
    const CredentialsReplyPtr reply = credentials_manager.ReadPasswordAsync(u"subsonic"_s);
    ASSERT_TRUE(WaitForReply(reply));
    ASSERT_TRUE(reply->success());
  }
  EXPECT_EQ(u"kwallet"_s, SettingsValue(CredentialsManager::kAutoBackend));

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::LibSecret << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
  const CredentialsReplyPtr reply = credentials_manager.ReadPasswordAsync(u"subsonic"_s);
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_TRUE(reply->success());
  EXPECT_EQ(u"secret"_s, reply->password());

}

// The settings file is only used when no secure backend is available, it's not remembered, so a secure backend is used when it's available later.
TEST_F(CredentialsManagerTest, SettingsBackendNotRemembered) {

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>() << BackendType::KWallet, &stores_);
  const CredentialsReplyPtr reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"secret"_s);
  ASSERT_TRUE(WaitForReply(reply));
  ASSERT_TRUE(reply->success());
  EXPECT_EQ(u"secret"_s, stores_[BackendType::Settings].value(u"subsonic"_s));
  EXPECT_TRUE(SettingsValue(CredentialsManager::kAutoBackend).isEmpty());

}

// A password stored in the settings file while no secure backend was available is moved to the secure backend when it's available.
TEST_F(CredentialsManagerTest, PasswordMovedFromSettingsToSecureBackend) {

  stores_[BackendType::Settings].insert(u"subsonic"_s, u"secret"_s);

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
  const CredentialsReplyPtr reply = credentials_manager.ReadPasswordAsync(u"subsonic"_s);
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_TRUE(reply->success());
  EXPECT_EQ(u"secret"_s, reply->password());
  EXPECT_EQ(u"secret"_s, stores_[BackendType::KWallet].value(u"subsonic"_s));
  EXPECT_FALSE(stores_[BackendType::Settings].contains(u"subsonic"_s));
  EXPECT_EQ(u"kwallet"_s, SettingsValue(CredentialsManager::kAutoBackend));

}

// The backend a password is moved to is remembered before the password is deleted from the settings file, so the password is found on the next start, also when Strawberry exits before the request is finished.
TEST_F(CredentialsManagerTest, BackendRememberedBeforePasswordDeletedFromSettingsWhenMoving) {

  stores_[BackendType::Settings].insert(u"subsonic"_s, u"secret"_s);

  PendingWrites pending_writes;
  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
  credentials_manager.SetPendingWrites(BackendType::Settings, &pending_writes);

  const CredentialsReplyPtr reply = credentials_manager.ReadPasswordAsync(u"subsonic"_s);
  QElapsedTimer timer;
  timer.start();
  while (pending_writes.isEmpty() && timer.elapsed() < 5000) {
    QCoreApplication::processEvents();
  }
  ASSERT_EQ(1, pending_writes.count());
  EXPECT_EQ(u"secret"_s, stores_[BackendType::KWallet].value(u"subsonic"_s));
  // The settings file is read, since other settings instances in this process see the remembered backend before it is written.
  EXPECT_TRUE(SettingsFileContains("auto_backend=kwallet"));

  pending_writes.takeFirst()();
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_TRUE(reply->success());
  EXPECT_FALSE(stores_[BackendType::Settings].contains(u"subsonic"_s));
  EXPECT_EQ(u"kwallet"_s, SettingsValue(CredentialsManager::kAutoBackend));

}

// When the settings file can't be read, the error is returned, not that the password was not found.
TEST_F(CredentialsManagerTest, SettingsReadErrorReturnedWhenPasswordNotFoundInSecureBackend) {

  stores_[BackendType::Settings].insert(u"subsonic"_s, u"secret"_s);

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
  credentials_manager.SetReadFailingBackendTypes(QList<BackendType>() << BackendType::Settings);
  const CredentialsReplyPtr reply = credentials_manager.ReadPasswordAsync(u"subsonic"_s);
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_FALSE(reply->success());
  EXPECT_EQ(u"Read failed."_s, reply->error());
  EXPECT_FALSE(stores_[BackendType::KWallet].contains(u"subsonic"_s));
  EXPECT_EQ(u"secret"_s, stores_[BackendType::Settings].value(u"subsonic"_s));

}

// When the password can't be moved to the secure backend, it's still returned, and kept in the settings file.
TEST_F(CredentialsManagerTest, PasswordKeptInSettingsWhenMovingFails) {

  stores_[BackendType::Settings].insert(u"subsonic"_s, u"secret"_s);

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_, QList<BackendType>() << BackendType::KWallet);
  const CredentialsReplyPtr reply = credentials_manager.ReadPasswordAsync(u"subsonic"_s);
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_TRUE(reply->success());
  EXPECT_EQ(u"secret"_s, reply->password());
  EXPECT_EQ(u"secret"_s, stores_[BackendType::Settings].value(u"subsonic"_s));
  EXPECT_TRUE(SettingsValue(CredentialsManager::kAutoBackend).isEmpty());

}

// A deleted password is deleted from the settings file too, so it's not moved back from there when it's read.
TEST_F(CredentialsManagerTest, DeletedPasswordNotMovedBackFromSettings) {

  stores_[BackendType::KWallet].insert(u"subsonic"_s, u"new"_s);
  stores_[BackendType::Settings].insert(u"subsonic"_s, u"old"_s);

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
  const CredentialsReplyPtr delete_reply = credentials_manager.DeletePasswordAsync(u"subsonic"_s);
  ASSERT_TRUE(WaitForReply(delete_reply));
  ASSERT_TRUE(delete_reply->success());
  const CredentialsReplyPtr read_reply = credentials_manager.ReadPasswordAsync(u"subsonic"_s);
  ASSERT_TRUE(WaitForReply(read_reply));
  EXPECT_EQ(CredentialsResult::Status::NotFound, read_reply->result().status);
  EXPECT_FALSE(stores_[BackendType::KWallet].contains(u"subsonic"_s));
  EXPECT_FALSE(stores_[BackendType::Settings].contains(u"subsonic"_s));

}

// When the password can't be deleted from the settings file, deleting fails, since it would be moved back from there when it's read.
TEST_F(CredentialsManagerTest, DeleteFailsWhenDeletingFromSettingsFails) {

  stores_[BackendType::KWallet].insert(u"subsonic"_s, u"new"_s);
  stores_[BackendType::Settings].insert(u"subsonic"_s, u"old"_s);

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_, QList<BackendType>() << BackendType::Settings);
  const CredentialsReplyPtr reply = credentials_manager.DeletePasswordAsync(u"subsonic"_s);
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_EQ(CredentialsResult::Status::Error, reply->result().status);

}

// A password deleted with a selected backend is deleted from the settings file too, otherwise it would be moved back from there when Auto mode is selected later.
TEST_F(CredentialsManagerTest, PasswordDeletedWithSelectedBackendNotMovedBackFromSettings) {

  SetSettingsValue(CredentialsManager::kBackend, u"kwallet"_s);
  stores_[BackendType::KWallet].insert(u"subsonic"_s, u"new"_s);
  stores_[BackendType::Settings].insert(u"subsonic"_s, u"old"_s);

  {
    TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
    const CredentialsReplyPtr reply = credentials_manager.DeletePasswordAsync(u"subsonic"_s);
    ASSERT_TRUE(WaitForReply(reply));
    ASSERT_TRUE(reply->success());
  }
  EXPECT_FALSE(stores_[BackendType::Settings].contains(u"subsonic"_s));

  SetSettingsValue(CredentialsManager::kBackend, u"auto"_s);
  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
  const CredentialsReplyPtr reply = credentials_manager.ReadPasswordAsync(u"subsonic"_s);
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_EQ(CredentialsResult::Status::NotFound, reply->result().status);
  EXPECT_FALSE(stores_[BackendType::KWallet].contains(u"subsonic"_s));

}

// Regression test: saving succeeded when the old password could not be deleted from the settings file, then it was used when the secure backend was not available.
TEST_F(CredentialsManagerTest, SaveFailsWhenDeletingOldPasswordFromSettingsFails) {

  stores_[BackendType::Settings].insert(u"subsonic"_s, u"old"_s);

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_, QList<BackendType>() << BackendType::Settings);
  const CredentialsReplyPtr reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"new"_s);
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_EQ(CredentialsResult::Status::Error, reply->result().status);
  EXPECT_EQ(u"new"_s, stores_[BackendType::KWallet].value(u"subsonic"_s));
  EXPECT_EQ(u"kwallet"_s, SettingsValue(CredentialsManager::kAutoBackend));

}

// Regression test: a save which finished after the settings file was selected deleted the password in the settings file.
TEST_F(CredentialsManagerTest, PasswordKeptInSettingsWhenSettingsSelectedWhileSaving) {

  stores_[BackendType::Settings].insert(u"subsonic"_s, u"old"_s);

  PendingWrites pending_writes;
  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
  credentials_manager.SetPendingWrites(BackendType::KWallet, &pending_writes);

  const CredentialsReplyPtr reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"new"_s);
  QElapsedTimer timer;
  timer.start();
  while (pending_writes.isEmpty() && timer.elapsed() < 5000) {
    QCoreApplication::processEvents();
  }
  ASSERT_EQ(1, pending_writes.count());

  CredentialsManager::SaveBackend(BackendType::Settings);
  credentials_manager.ReloadSettings();
  QCoreApplication::processEvents();

  pending_writes.takeFirst()();
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_TRUE(reply->success());
  EXPECT_EQ(u"old"_s, stores_[BackendType::Settings].value(u"subsonic"_s));

}

// Regression test: the password in the settings file was deleted after a save, also when the settings file was selected while it was deleted.
TEST_F(CredentialsManagerTest, PasswordSavedInSettingsAgainWhenSettingsSelectedWhileDeletingAfterSave) {

  stores_[BackendType::Settings].insert(u"subsonic"_s, u"old"_s);

  PendingWrites pending_writes;
  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
  credentials_manager.SetPendingWrites(BackendType::Settings, &pending_writes);

  const CredentialsReplyPtr reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"new"_s);
  QElapsedTimer timer;
  timer.start();
  while (pending_writes.isEmpty() && timer.elapsed() < 5000) {
    QCoreApplication::processEvents();
  }
  ASSERT_EQ(1, pending_writes.count());
  ASSERT_EQ(u"new"_s, stores_[BackendType::KWallet].value(u"subsonic"_s));

  CredentialsManager::SaveBackend(BackendType::Settings);
  credentials_manager.ReloadSettings();
  QCoreApplication::processEvents();

  // The password is deleted from the settings file, then saved there again.
  while (!reply->finished() && timer.elapsed() < 5000) {
    if (!pending_writes.isEmpty()) pending_writes.takeFirst()();
    QCoreApplication::processEvents();
  }
  ASSERT_TRUE(reply->finished());
  EXPECT_TRUE(reply->success());
  EXPECT_EQ(u"old"_s, stores_[BackendType::Settings].value(u"subsonic"_s));

}

// Regression test: the old password was saved in the settings file again when Auto was selected while it was deleted, although Auto uses the backend which stored the new password.
TEST_F(CredentialsManagerTest, OldPasswordNotSavedInSettingsAgainWhenAutoUsesSameBackend) {

  stores_[BackendType::Settings].insert(u"subsonic"_s, u"old"_s);
  CredentialsManager::SaveBackend(BackendType::KWallet);

  PendingWrites pending_writes;
  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
  credentials_manager.SetPendingWrites(BackendType::Settings, &pending_writes);

  const CredentialsReplyPtr reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"new"_s);
  QElapsedTimer timer;
  timer.start();
  while (pending_writes.isEmpty() && timer.elapsed() < 5000) {
    QCoreApplication::processEvents();
  }
  ASSERT_EQ(1, pending_writes.count());

  CredentialsManager::SaveBackend(BackendType::Auto);

  while (!reply->finished() && timer.elapsed() < 5000) {
    if (!pending_writes.isEmpty()) pending_writes.takeFirst()();
    QCoreApplication::processEvents();
  }
  ASSERT_TRUE(reply->finished());
  EXPECT_TRUE(reply->success());
  EXPECT_EQ(u"new"_s, stores_[BackendType::KWallet].value(u"subsonic"_s));
  EXPECT_FALSE(stores_[BackendType::Settings].contains(u"subsonic"_s));

}

// Saving a password in a secure backend deletes the old password in the settings file, otherwise it would be used when no secure backend is available.
TEST_F(CredentialsManagerTest, SavingDeletesOldPasswordFromSettings) {

  stores_[BackendType::Settings].insert(u"subsonic"_s, u"old"_s);

  {
    TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
    const CredentialsReplyPtr reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"new"_s);
    ASSERT_TRUE(WaitForReply(reply));
    ASSERT_TRUE(reply->success());
  }
  EXPECT_EQ(u"new"_s, stores_[BackendType::KWallet].value(u"subsonic"_s));
  EXPECT_FALSE(stores_[BackendType::Settings].contains(u"subsonic"_s));

  // The secure backend is remembered, and not available after a restart, the old password is not returned, and the secure backend is still remembered.
  {
    TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>() << BackendType::KWallet, &stores_);
    const CredentialsReplyPtr reply = credentials_manager.ReadPasswordAsync(u"subsonic"_s);
    ASSERT_TRUE(WaitForReply(reply));
    EXPECT_EQ(CredentialsResult::Status::NotFound, reply->result().status);
    EXPECT_EQ(u"kwallet"_s, SettingsValue(CredentialsManager::kAutoBackend));
  }

  // The settings file is used when no backend is remembered and the secure backend is not available, and the old password is not returned.
  SetSettingsValue(CredentialsManager::kAutoBackend, QString());
  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>() << BackendType::KWallet, &stores_);
  const CredentialsReplyPtr reply = credentials_manager.ReadPasswordAsync(u"subsonic"_s);
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_EQ(CredentialsResult::Status::NotFound, reply->result().status);

}

}  // namespace

// A save fails when the backend which stores the password can't be remembered, so the settings pages save it again, then the backend is remembered.
TEST_F(CredentialsManagerTest, SaveFailsWhenBackendCannotBeRemembered) {

  QString file_name;
  {
    Settings s;
    s.setValue(u"test"_s, true);
    s.sync();
    file_name = s.fileName();
  }
  ASSERT_TRUE(QFile::exists(file_name));
  const QFile::Permissions permissions = QFile::permissions(file_name);
  ASSERT_TRUE(QFile::setPermissions(file_name, QFile::ReadOwner));
  if (QFileInfo(file_name).isWritable()) {
    QFile::setPermissions(file_name, permissions);
    GTEST_SKIP() << "The settings file can't be made read-only, for example when running as root.";
  }

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
  const CredentialsReplyPtr failed_reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"secret"_s);
  const bool failed_reply_finished = WaitForReply(failed_reply);
  QFile::setPermissions(file_name, permissions);
  ASSERT_TRUE(failed_reply_finished);
  EXPECT_FALSE(failed_reply->success());
  EXPECT_EQ(u"secret"_s, stores_[BackendType::KWallet].value(u"subsonic"_s));

  const CredentialsReplyPtr reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"secret"_s);
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_TRUE(reply->success());

  QFile file(file_name);
  ASSERT_TRUE(file.open(QIODevice::ReadOnly));
  EXPECT_TRUE(file.readAll().contains("auto_backend=kwallet"));

}

// The backend which stores a saved password is remembered before the old password is deleted from the settings file, so the password is found on the next start, also when Strawberry exits before the request is finished.
TEST_F(CredentialsManagerTest, BackendRememberedBeforeOldPasswordDeletedFromSettingsWhenSaving) {

  stores_[BackendType::Settings].insert(u"subsonic"_s, u"old"_s);

  PendingWrites pending_writes;
  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
  credentials_manager.SetPendingWrites(BackendType::Settings, &pending_writes);

  const CredentialsReplyPtr reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"new"_s);
  QElapsedTimer timer;
  timer.start();
  while (pending_writes.isEmpty() && timer.elapsed() < 5000) {
    QCoreApplication::processEvents();
  }
  ASSERT_EQ(1, pending_writes.count());
  EXPECT_EQ(u"new"_s, stores_[BackendType::KWallet].value(u"subsonic"_s));
  // The settings file is read, since other settings instances in this process see the remembered backend before it is written.
  EXPECT_TRUE(SettingsFileContains("auto_backend=kwallet"));

  pending_writes.takeFirst()();
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_TRUE(reply->success());
  EXPECT_FALSE(stores_[BackendType::Settings].contains(u"subsonic"_s));

}

// A save fails when the old password can't be saved in the settings file again after the settings file was selected while it was deleted, so the settings pages save the password again.
TEST_F(CredentialsManagerTest, SaveFailsWhenPasswordNotSavedInSettingsAgain) {

  stores_[BackendType::Settings].insert(u"subsonic"_s, u"old"_s);

  PendingWrites pending_writes;
  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
  credentials_manager.SetPendingWrites(BackendType::Settings, &pending_writes);

  const CredentialsReplyPtr reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"new"_s);
  QElapsedTimer timer;
  timer.start();
  while (pending_writes.isEmpty() && timer.elapsed() < 5000) {
    QCoreApplication::processEvents();
  }
  ASSERT_EQ(1, pending_writes.count());

  CredentialsManager::SaveBackend(BackendType::Settings);
  credentials_manager.ReloadSettings();
  QCoreApplication::processEvents();
  credentials_manager.SetSaveFailingBackendTypes(QList<BackendType>() << BackendType::Settings);

  // The password is deleted from the settings file, then saving it there again fails.
  while (!reply->finished() && timer.elapsed() < 5000) {
    if (!pending_writes.isEmpty()) pending_writes.takeFirst()();
    QCoreApplication::processEvents();
  }
  ASSERT_TRUE(reply->finished());
  EXPECT_FALSE(reply->success());
  EXPECT_FALSE(stores_[BackendType::Settings].contains(u"subsonic"_s));

}

// A settings file which can't be parsed returns an error, not that the password was not found.
TEST_F(CredentialsManagerTest, SettingsBackendReturnsErrorWhenSettingsFileCannotBeParsed) {

  QString file_name;
  {
    Settings s;
    s.setValue(u"test"_s, true);
    s.sync();
    file_name = s.fileName();
  }

  QFile file(file_name);
  ASSERT_TRUE(file.open(QIODevice::ReadOnly));
  const QByteArray data = file.readAll();
  file.close();

  ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Append));
  // An unterminated section header is a format error on every Qt version.
  file.write("\n[broken\n");
  file.close();

  CredentialsBackendSettings backend;
  const CredentialsResult result = backend.ReadPassword(u"subsonic"_s);

  ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
  file.write(data);
  file.close();

  EXPECT_EQ(CredentialsResult::Status::Error, result.status);

}

// With a selected backend, a save doesn't fail when only the backend can't be remembered, it's only used when Auto is selected later.
TEST_F(CredentialsManagerTest, SaveWithSelectedBackendSucceedsWhenBackendCannotBeRemembered) {

  SetSettingsValue(CredentialsManager::kBackend, u"kwallet"_s);

  QString file_name;
  {
    Settings s;
    s.sync();
    file_name = s.fileName();
  }
  ASSERT_TRUE(QFile::exists(file_name));
  const QFile::Permissions permissions = QFile::permissions(file_name);
  ASSERT_TRUE(QFile::setPermissions(file_name, QFile::ReadOwner));
  if (QFileInfo(file_name).isWritable()) {
    QFile::setPermissions(file_name, permissions);
    GTEST_SKIP() << "The settings file can't be made read-only, for example when running as root.";
  }

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::LibSecret << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
  const CredentialsReplyPtr reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"secret"_s);
  const bool reply_finished = WaitForReply(reply);
  QFile::setPermissions(file_name, permissions);
  ASSERT_TRUE(reply_finished);
  EXPECT_TRUE(reply->success());
  EXPECT_EQ(u"secret"_s, stores_[BackendType::KWallet].value(u"subsonic"_s));

}

// A save fails when the old password in the settings file can't be read, and it's not deleted, since it couldn't be saved there again when the settings file is selected while it's deleted.
TEST_F(CredentialsManagerTest, SaveFailsWhenOldPasswordCannotBeReadFromSettings) {

  stores_[BackendType::Settings].insert(u"subsonic"_s, u"old"_s);

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
  credentials_manager.SetReadFailingBackendTypes(QList<BackendType>() << BackendType::Settings);
  const CredentialsReplyPtr reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"new"_s);
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_FALSE(reply->success());
  EXPECT_EQ(u"new"_s, stores_[BackendType::KWallet].value(u"subsonic"_s));
  EXPECT_EQ(u"old"_s, stores_[BackendType::Settings].value(u"subsonic"_s));

}

// A password which was moved to the secure backend, but couldn't be deleted from the settings file, is deleted there when it's read again.
TEST_F(CredentialsManagerTest, MovedPasswordDeletedFromSettingsWhenReadAgain) {

  stores_[BackendType::KWallet].insert(u"subsonic"_s, u"secret"_s);
  stores_[BackendType::Settings].insert(u"subsonic"_s, u"secret"_s);

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
  const CredentialsReplyPtr reply = credentials_manager.ReadPasswordAsync(u"subsonic"_s);
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_TRUE(reply->success());
  EXPECT_EQ(u"secret"_s, reply->password());
  EXPECT_EQ(u"secret"_s, stores_[BackendType::KWallet].value(u"subsonic"_s));
  EXPECT_FALSE(stores_[BackendType::Settings].contains(u"subsonic"_s));
  EXPECT_EQ(u"kwallet"_s, SettingsValue(CredentialsManager::kAutoBackend));

}

// Passwords are only moved in Auto mode, so reading a password with a selected backend doesn't delete the same password from the settings file.
TEST_F(CredentialsManagerTest, SamePasswordKeptInSettingsWhenReadWithSelectedBackend) {

  stores_[BackendType::KWallet].insert(u"subsonic"_s, u"secret"_s);
  stores_[BackendType::Settings].insert(u"subsonic"_s, u"secret"_s);
  CredentialsManager::SaveBackend(BackendType::KWallet);

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
  const CredentialsReplyPtr reply = credentials_manager.ReadPasswordAsync(u"subsonic"_s);
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_TRUE(reply->success());
  EXPECT_EQ(u"secret"_s, reply->password());
  EXPECT_EQ(u"secret"_s, stores_[BackendType::Settings].value(u"subsonic"_s));

}

// Only the password which was moved is deleted from the settings file when it's read from the secure backend, another password is kept.
TEST_F(CredentialsManagerTest, OtherPasswordKeptInSettingsWhenRead) {

  stores_[BackendType::KWallet].insert(u"subsonic"_s, u"secret"_s);
  stores_[BackendType::Settings].insert(u"subsonic"_s, u"old"_s);

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
  const CredentialsReplyPtr reply = credentials_manager.ReadPasswordAsync(u"subsonic"_s);
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_TRUE(reply->success());
  EXPECT_EQ(u"secret"_s, reply->password());
  EXPECT_EQ(u"old"_s, stores_[BackendType::Settings].value(u"subsonic"_s));

}

// A password in the system settings is not read, it would still be read after it was deleted from the user settings, and moved back to a secure backend.
TEST_F(CredentialsManagerTest, SettingsBackendDoesNotReadSystemSettings) {

  {
    Settings s(QSettings::SystemScope);
    s.beginGroup(u"Credentials"_s);
    s.setValue(u"subsonic"_s, QString::fromLatin1(QByteArray("secret").toBase64()));
    s.endGroup();
    s.sync();
    ASSERT_EQ(QSettings::NoError, s.status());
  }

  CredentialsBackendSettings backend;
  const CredentialsResult result = backend.ReadPassword(u"subsonic"_s);

  {
    Settings s(QSettings::SystemScope);
    s.remove(u"Credentials"_s);
  }

  EXPECT_EQ(CredentialsResult::Status::NotFound, result.status);

}

// A request waiting for the remembered backend to be checked runs with the backend selected while it was checked, not with the remembered backend.
TEST_F(CredentialsManagerTest, PasswordSavedToBackendSelectedWhileRememberedBackendIsChecked) {

  SetSettingsValue(CredentialsManager::kAutoBackend, u"kwallet"_s);

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::LibSecret << BackendType::KWallet << BackendType::Settings, QList<BackendType>() << BackendType::KWallet, &stores_);
  const CredentialsReplyPtr read_reply = credentials_manager.ReadPasswordAsync(u"subsonic"_s);
  ASSERT_TRUE(WaitForReply(read_reply));

  // The remembered backend is available when it's checked again, but the settings file is selected meanwhile.
  credentials_manager.SetUnavailableBackendTypes(QList<BackendType>());
  credentials_manager.SetCheckAvailableHook([]() { CredentialsManager::SaveBackend(BackendType::Settings); });

  const CredentialsReplyPtr reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"secret"_s);
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_TRUE(reply->success());
  EXPECT_EQ(u"secret"_s, stores_[BackendType::Settings].value(u"subsonic"_s));
  EXPECT_FALSE(stores_[BackendType::KWallet].contains(u"subsonic"_s));

}

// Regression test: a request waiting for the backend to be detected ran with the detected backend, when another backend was selected while it was detected, and the settings were not reloaded before that.
TEST_F(CredentialsManagerTest, PasswordSavedToBackendSelectedWhileBackendIsDetected) {

  TestCredentialsManager credentials_manager(QList<BackendType>() << BackendType::KWallet << BackendType::Settings, QList<BackendType>(), &stores_);
  credentials_manager.SetCheckAvailableHook([]() { CredentialsManager::SaveBackend(BackendType::Settings); });

  const CredentialsReplyPtr reply = credentials_manager.SavePasswordAsync(u"subsonic"_s, u"secret"_s);
  ASSERT_TRUE(WaitForReply(reply));
  EXPECT_TRUE(reply->success());
  EXPECT_EQ(u"secret"_s, stores_[BackendType::Settings].value(u"subsonic"_s));
  EXPECT_FALSE(stores_[BackendType::KWallet].contains(u"subsonic"_s));

}

// A system settings file which can't be read doesn't make reading a password from the user settings fail.
TEST_F(CredentialsManagerTest, SettingsBackendReadsPasswordWhenSystemSettingsCannotBeRead) {

#ifdef Q_OS_WIN
  GTEST_SKIP() << "Files can't be made unreadable with the permissions on Windows.";
#else
  CredentialsBackendSettings backend;
  ASSERT_TRUE(backend.SavePassword(u"subsonic"_s, u"secret"_s).success());

  const QString file_name = Settings(QSettings::SystemScope).fileName();
  ASSERT_TRUE(QDir().mkpath(QFileInfo(file_name).absolutePath()));
  {
    QFile file(file_name);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.write("[General]\nkey=value\n");
  }
  ASSERT_TRUE(QFile::setPermissions(file_name, QFile::Permissions()));
  if (QFileInfo(file_name).isReadable()) {
    QFile::remove(file_name);
    backend.DeletePassword(u"subsonic"_s);
    GTEST_SKIP() << "The system settings file can't be made unreadable, for example when running as root.";
  }

  const CredentialsResult result = backend.ReadPassword(u"subsonic"_s);

  QFile::setPermissions(file_name, QFile::ReadOwner | QFile::WriteOwner);
  QFile::remove(file_name);
  backend.DeletePassword(u"subsonic"_s);

  EXPECT_EQ(CredentialsResult::Status::Success, result.status);
  EXPECT_EQ(u"secret"_s, result.password);
#endif

}

// A user settings file which can't be read returns an error, otherwise the password in it would look deleted, and be moved to a secure backend again when it can be read later.
TEST_F(CredentialsManagerTest, SettingsBackendReturnsErrorWhenUserSettingsCannotBeRead) {

#ifdef Q_OS_WIN
  GTEST_SKIP() << "Files can't be made unreadable with the permissions on Windows.";
#else
  CredentialsBackendSettings backend;
  ASSERT_TRUE(backend.SavePassword(u"subsonic"_s, u"secret"_s).success());

  const QString file_name = Settings().fileName();
  const QFile::Permissions permissions = QFile::permissions(file_name);
  ASSERT_TRUE(QFile::setPermissions(file_name, QFile::Permissions()));
  if (QFileInfo(file_name).isReadable()) {
    QFile::setPermissions(file_name, permissions);
    backend.DeletePassword(u"subsonic"_s);
    GTEST_SKIP() << "The settings file can't be made unreadable, for example when running as root.";
  }

  const CredentialsResult result = backend.ReadPassword(u"subsonic"_s);

  QFile::setPermissions(file_name, permissions);
  backend.DeletePassword(u"subsonic"_s);

  EXPECT_EQ(CredentialsResult::Status::Error, result.status);
#endif

}

// A user settings file in a directory which can't be searched returns an error, since it looks missing, and the password in it would look deleted.
TEST_F(CredentialsManagerTest, SettingsBackendReturnsErrorWhenUserSettingsDirectoryCannotBeSearched) {

#ifdef Q_OS_WIN
  GTEST_SKIP() << "Directories don't have a search permission on Windows.";
#else
  CredentialsBackendSettings backend;
  ASSERT_TRUE(backend.SavePassword(u"subsonic"_s, u"secret"_s).success());

  const QString dir_name = QFileInfo(Settings().fileName()).absolutePath();
  const QFile::Permissions permissions = QFile::permissions(dir_name);
  ASSERT_TRUE(QFile::setPermissions(dir_name, QFile::ReadOwner | QFile::WriteOwner));
  if (QFileInfo::exists(Settings().fileName())) {
    QFile::setPermissions(dir_name, permissions);
    backend.DeletePassword(u"subsonic"_s);
    GTEST_SKIP() << "The settings directory can't be made unsearchable, for example when running as root.";
  }

  const CredentialsResult result = backend.ReadPassword(u"subsonic"_s);

  QFile::setPermissions(dir_name, permissions);
  backend.DeletePassword(u"subsonic"_s);

  EXPECT_EQ(CredentialsResult::Status::Error, result.status);
#endif

}

// A directory instead of the user settings file returns an error, it's readable, but can't be opened as a settings file.
TEST_F(CredentialsManagerTest, SettingsBackendReturnsErrorWhenUserSettingsFileIsDirectory) {

#ifdef Q_OS_WIN
  GTEST_SKIP() << "The settings can be stored in the registry on Windows.";
#else
  CredentialsBackendSettings backend;
  const QString file_name = Settings().fileName();
  QFile::remove(file_name);
  ASSERT_TRUE(QDir().mkpath(file_name));

  const CredentialsResult result = backend.ReadPassword(u"subsonic"_s);

  EXPECT_TRUE(QDir().rmdir(file_name));

  EXPECT_EQ(CredentialsResult::Status::Error, result.status);
  EXPECT_EQ(CredentialsResult::Status::NotFound, backend.ReadPassword(u"subsonic"_s).status);
#endif

}

// A user settings file which is a symbolic link to a file in a directory which can't be searched returns an error, the directory of the link can be searched.
TEST_F(CredentialsManagerTest, SettingsBackendReturnsErrorWhenUserSettingsLinkTargetCannotBeSearched) {

#ifdef Q_OS_WIN
  GTEST_SKIP() << "Directories don't have a search permission on Windows.";
#else
  CredentialsBackendSettings backend;
  ASSERT_TRUE(backend.SavePassword(u"subsonic"_s, u"secret"_s).success());

  const QString file_name = Settings().fileName();
  const QString target_dir_name = QFileInfo(file_name).absolutePath() + u"/target"_s;
  const QString target_file_name = target_dir_name + u"/settings"_s;
  ASSERT_TRUE(QDir().mkpath(target_dir_name));
  ASSERT_TRUE(QFile::rename(file_name, target_file_name));
  ASSERT_TRUE(QFile::link(target_file_name, file_name));
  const QFile::Permissions permissions = QFile::permissions(target_dir_name);
  ASSERT_TRUE(QFile::setPermissions(target_dir_name, QFile::ReadOwner | QFile::WriteOwner));
  const bool searchable = QFileInfo::exists(target_file_name);

  const CredentialsResult result = backend.ReadPassword(u"subsonic"_s);

  EXPECT_TRUE(QFile::setPermissions(target_dir_name, permissions));
  EXPECT_TRUE(QFile::remove(file_name));
  EXPECT_TRUE(QDir(target_dir_name).removeRecursively());

  if (searchable) {
    GTEST_SKIP() << "The directory can't be made unsearchable, for example when running as root.";
  }

  EXPECT_EQ(CredentialsResult::Status::Error, result.status);
#endif

}
