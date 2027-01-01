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

#include <utility>

#include <QtGlobal>
#include <QObject>
#include <QList>
#include <QQueue>
#include <QByteArray>
#include <QString>
#include <QSettings>

#include "includes/scoped_ptr.h"
#include "core/logging.h"
#include "settings/settings.h"
#include "credentialsmanager.h"
#include "credentialsreply.h"
#include "credentialsresult.h"
#include "credentialsbackendinterface.h"
#include "credentialsblockingbackend.h"
#include "credentialsbackendsettings.h"

#ifdef HAVE_KWALLET
#  include "credentialsbackendkwallet.h"
#endif
#ifdef HAVE_GNOME_KEYRING
#  include "credentialsbackendgnomekeyring.h"
#endif
#ifdef HAVE_LIBSECRET
#  include "credentialsbackendlibsecret.h"
#endif
#ifdef Q_OS_WIN32
#  include "credentialsbackendwincred.h"
#endif
#ifdef Q_OS_MACOS
#  include "credentialsbackendkeychain.h"
#endif

using namespace Qt::Literals::StringLiterals;

CredentialsManager::CredentialsManager(QObject *parent)
    : QObject(parent),
      backend_type_(BackendType::Auto),
      auto_backend_type_(BackendType::Auto),
      reset_backend_(false),
      backend_state_(BackendState::Uninitialized),
      current_backend_type_(BackendType::Auto),
      candidate_backend_type_(BackendType::Auto),
      candidate_backend_is_selected_(false),
      auto_backend_unavailable_(false),
      auto_backend_unsaved_(false),
      request_running_(false) {

  setObjectName(QLatin1String(QObject::metaObject()->className()));

  ReloadSettings();

}

CredentialsManager::~CredentialsManager() = default;

QString CredentialsManager::BackendToString(const BackendType backend) {

  switch (backend) {
    case BackendType::Auto:
      return u"auto"_s;
    case BackendType::KWallet:
      return u"kwallet"_s;
    case BackendType::GnomeKeyring:
      return u"gnomekeyring"_s;
    case BackendType::LibSecret:
      return u"libsecret"_s;
    case BackendType::WindowsCredentialManager:
      return u"wincred"_s;
    case BackendType::Keychain:
      return u"keychain"_s;
    case BackendType::Settings:
      return u"settings"_s;
  }

  return u"auto"_s;

}

CredentialsManager::BackendType CredentialsManager::BackendFromString(const QString &backend) {

  const QString backend_lower = backend.toLower();

  if (backend_lower == "kwallet"_L1) return BackendType::KWallet;
  if (backend_lower == "gnomekeyring"_L1) return BackendType::GnomeKeyring;
  if (backend_lower == "libsecret"_L1) return BackendType::LibSecret;
  if (backend_lower == "wincred"_L1) return BackendType::WindowsCredentialManager;
  if (backend_lower == "keychain"_L1) return BackendType::Keychain;
  if (backend_lower == "settings"_L1) return BackendType::Settings;

  return BackendType::Auto;

}

// Returns the translated name of the backend for the settings.
QString CredentialsManager::BackendDisplayName(const BackendType backend) {

  switch (backend) {
    case BackendType::Auto:
      return tr("Automatic");
    case BackendType::KWallet:
      return tr("KWallet");
    case BackendType::GnomeKeyring:
      return tr("GNOME Keyring");
    case BackendType::LibSecret:
      return tr("Secret Service (libsecret)");
    case BackendType::WindowsCredentialManager:
      return tr("Windows Credential Manager");
    case BackendType::Keychain:
      return tr("Keychain");
    case BackendType::Settings:
      return tr("Settings file (not secure)");
  }

  return tr("Automatic");

}

// Saves the backend selected in the settings.
// The remembered backend is not changed, it's the backend which stored or returned passwords, also while another backend was selected, so it's used when Auto is selected later.
// The next request uses the new backend, ReloadSettings() reinitializes the backend before that.
void CredentialsManager::SaveBackend(const BackendType backend_type) {

  // The remembered backend is not changed, it's the backend which stored or returned passwords, also with a selected backend, so it's used first when Auto is selected.
  // The selected backend is not remembered instead, since it can be unsupported or unavailable, then another backend stores the passwords.
  Settings s;
  s.beginGroup(kSettingsGroup);
  s.setValue(kBackend, BackendToString(backend_type));
  s.endGroup();

}

// Identifies the backend selected in the settings.
// The settings pages compare it to save a password again when the backend was changed after they read it, since it's not in the new backend.
QString CredentialsManager::BackendSelection() {

  Settings s;
  s.beginGroup(kSettingsGroup);
  // The remembered backend is not included, it's not changed by selecting a backend, only when a backend stored or returned a password.
  const QString backend_selection = s.value(kBackend, BackendToString(BackendType::Auto)).toString();
  s.endGroup();

  return backend_selection;

}

// Returns the backends compiled in for this platform, excluding Auto.
QList<CredentialsManager::BackendType> CredentialsManager::SupportedBackends() {

  QList<BackendType> backend_types;

#ifdef HAVE_KWALLET
  backend_types << BackendType::KWallet;
#endif
#ifdef HAVE_GNOME_KEYRING
  backend_types << BackendType::GnomeKeyring;
#endif
#ifdef HAVE_LIBSECRET
  backend_types << BackendType::LibSecret;
#endif
#ifdef Q_OS_WIN32
  backend_types << BackendType::WindowsCredentialManager;
#endif
#ifdef Q_OS_MACOS
  backend_types << BackendType::Keychain;
#endif
  backend_types << BackendType::Settings;

  return backend_types;

}

// Returns the automatically detected backends in order of preference.
QList<CredentialsManager::BackendType> CredentialsManager::AutoBackendTypes() const {

  QList<BackendType> backend_types = SupportedBackends();

#ifdef HAVE_KWALLET
  // Prefer KWallet on KDE Plasma, otherwise prefer the Secret Service backends.
  backend_types.removeAll(BackendType::KWallet);
  if (qgetenv("XDG_CURRENT_DESKTOP").toLower().contains("kde")) {
    backend_types.prepend(BackendType::KWallet);
  }
  else {
    backend_types.insert(backend_types.indexOf(BackendType::Settings), BackendType::KWallet);
  }
#endif

#ifdef HAVE_LIBSECRET
  // libsecret handles encryption of the session, so prefer it over our own Secret Service implementation.
  if (backend_types.contains(BackendType::GnomeKeyring)) {
    backend_types.removeAll(BackendType::LibSecret);
    backend_types.insert(backend_types.indexOf(BackendType::GnomeKeyring), BackendType::LibSecret);
  }
#endif

  return backend_types;

}

ScopedPtr<CredentialsBackendInterface> CredentialsManager::CreateBackend(const BackendType backend_type) {

  switch (backend_type) {
#ifdef HAVE_KWALLET
    case BackendType::KWallet:
      return ScopedPtr<CredentialsBackendInterface>(new CredentialsBackendKWallet);
#endif
#ifdef HAVE_GNOME_KEYRING
    case BackendType::GnomeKeyring:
      return ScopedPtr<CredentialsBackendInterface>(new CredentialsBackendGnomeKeyring);
#endif
#ifdef HAVE_LIBSECRET
    case BackendType::LibSecret:
      return ScopedPtr<CredentialsBackendInterface>(new CredentialsBackendLibSecret);
#endif
#ifdef Q_OS_WIN32
    case BackendType::WindowsCredentialManager:
      return ScopedPtr<CredentialsBackendInterface>(new CredentialsBlockingBackend(new CredentialsBackendWinCred));
#endif
#ifdef Q_OS_MACOS
    case BackendType::Keychain:
      return ScopedPtr<CredentialsBackendInterface>(new CredentialsBlockingBackend(new CredentialsBackendKeychain));
#endif
    case BackendType::Settings:
      return ScopedPtr<CredentialsBackendInterface>(new CredentialsBlockingBackend(new CredentialsBackendSettings));
    default:
      break;
  }

  return nullptr;

}

// Re-reads the selected backend from the settings, the backend is initialized again before the next request.
void CredentialsManager::ReloadSettings() {

  QMetaObject::invokeMethod(this, &CredentialsManager::StartNextRequest, Qt::QueuedConnection);

}

// Loads the settings, and returns whether the selected backend was changed since the backend was initialized, the backend of the running request is not used anymore then.
bool CredentialsManager::BackendChanged() {

  // The settings can be changed before the reload queued by ReloadSettings() runs, so they're read again.
  LoadSettings();
  return reset_backend_;

}

// Loads the settings, and returns whether another backend than the backend of the running request was selected, it's still used when for example Auto was selected and it's the remembered backend.
bool CredentialsManager::OtherBackendSelected() {

  return BackendChanged() && preferred_backend_type() != current_backend_type_;

}

// Uses the backend selected in the settings, the backend is initialized again before the next request when it was changed.
void CredentialsManager::LoadSettings() {

  // The settings are read in the thread of this object, since the remembered backend is saved by FinishRequest() in it.
  Settings s;
  s.beginGroup(kSettingsGroup);
  const BackendType backend_type = BackendFromString(s.value(kBackend, BackendToString(BackendType::Auto)).toString());
  const BackendType auto_backend_type = BackendFromString(s.value(kAutoBackend, BackendToString(BackendType::Auto)).toString());
  s.endGroup();

  if (backend_type == backend_type_ && auto_backend_type == auto_backend_type_) return;

  backend_type_ = backend_type;
  auto_backend_type_ = auto_backend_type;
  reset_backend_ = true;

}

// Finishes with Success and the password, NotFound if no password is stored for the service, or Error.
CredentialsReplyPtr CredentialsManager::ReadPasswordAsync(const QString &service) {

  CredentialsReplyPtr reply = CredentialsReply::Create(service);
  AddRequest(Request{ RequestType::Read, reply, QString() });

  return reply;

}

// Stores the password for the service, replacing any existing password.
// Saving an empty password deletes the stored password.
CredentialsReplyPtr CredentialsManager::SavePasswordAsync(const QString &service, const QString &password) {

  if (password.isEmpty()) {
    return DeletePasswordAsync(service);
  }

  CredentialsReplyPtr reply = CredentialsReply::Create(service);
  AddRequest(Request{ RequestType::Save, reply, password });

  return reply;

}

// Deletes the password for the service, finishes with Success if the password is deleted or did not exist.
CredentialsReplyPtr CredentialsManager::DeletePasswordAsync(const QString &service) {

  CredentialsReplyPtr reply = CredentialsReply::Create(service);
  AddRequest(Request{ RequestType::Delete, reply, QString() });

  return reply;

}

void CredentialsManager::AddRequest(const Request &request) {

  if (request.reply->service().isEmpty()) {
    request.reply->Finish(CredentialsResult::Error(u"Missing service name."_s));
    return;
  }

  // Can be called from any thread, the queue is only used in the thread of this object.
  QMetaObject::invokeMethod(this, [this, request]() {
    requests_.enqueue(request);
    StartNextRequest();
  }, Qt::QueuedConnection);

}

void CredentialsManager::StartNextRequest() {

  if (request_running_ || backend_state_ == BackendState::Initializing) return;

  // The backend selected in the settings is used, also when the settings were not reloaded yet, since passwords can be saved by the settings pages before the settings are reloaded.
  // The settings are also read again after the backend was initialized, since the selected backend can be changed while it's initialized, the waiting requests use the new backend then.
  LoadSettings();

  if (reset_backend_) {
    reset_backend_ = false;
    backend_.reset();
    backend_state_ = BackendState::Uninitialized;
  }

  if (requests_.isEmpty()) return;

  if (backend_state_ == BackendState::Uninitialized) {
    InitializeBackend();
    return;
  }

  request_running_ = true;

  const Request request = requests_.dequeue();

  // The remembered backend is checked again before each request while it's not available, since it's usually only temporarily unavailable, for example when the keyring daemon wasn't started yet.
  if (auto_backend_unavailable_) {
    CheckRememberedBackend(request);
    return;
  }

  RunRequest(request);

}

// Checks whether the remembered backend which was not available is available now, and uses it then.
void CredentialsManager::CheckRememberedBackend(const Request &request) {

  // The type of the backend is passed on, since the remembered backend can be changed in the settings while it's checked.
  const BackendType backend_type = auto_backend_type_;
  other_backend_ = CreateBackend(backend_type);
  if (!other_backend_) {
    RememberedBackendChecked(request, backend_type, false);
    return;
  }

  other_backend_->CheckAvailable([this, request, backend_type](const bool available) {
    // Handle the result after the backend has returned from the callback, since the backend is deleted.
    QMetaObject::invokeMethod(this, [this, request, backend_type, available]() { RememberedBackendChecked(request, backend_type, available); }, Qt::QueuedConnection);
  });

}

void CredentialsManager::RememberedBackendChecked(const Request &request, const BackendType backend_type, const bool available) {

  // The request is run again with the backend selected while the remembered backend was checked, the remembered backend is not used anymore.
  if (BackendChanged()) {
    other_backend_.reset();
    requests_.prepend(request);
    request_running_ = false;
    QMetaObject::invokeMethod(this, &CredentialsManager::StartNextRequest, Qt::QueuedConnection);
    return;
  }

  if (available) {
    qLog(Info) << "Credentials backend" << other_backend_->name() << "which stored passwords before is available now, using it.";
    backend_ = std::move(other_backend_);
    current_backend_type_ = backend_type;
    auto_backend_unavailable_ = false;
    RunRequest(request);
    return;
  }

  other_backend_.reset();

  // Passwords are only saved and deleted in the remembered backend, otherwise a newer or deleted password in another backend would be hidden by the password in the remembered backend when it's available again.
  if (request.type != RequestType::Read) {
    const QString error = tr("Credentials backend %1 which stored passwords before is not available. Select another credentials backend in the Behavior settings to use it instead, the passwords need to be entered again.").arg(BackendDisplayName(auto_backend_type_));
    qLog(Error) << "Failed to" << (request.type == RequestType::Save ? "save" : "delete") << "password for" << request.reply->service() << error;
    FinishRequest(request, CredentialsResult::Error(error), false);
    return;
  }

  RunRequest(request);

}

void CredentialsManager::RunRequest(const Request &request) {

  const CredentialsBackendInterface::ResultCallback callback = [this, request](const CredentialsResult &credentials_result) { RequestFinished(request, credentials_result); };
  const QString service = request.reply->service();

  switch (request.type) {
    case RequestType::Read:
      backend_->ReadPassword(service, callback);
      break;
    case RequestType::Save:
      backend_->SavePassword(service, request.password, callback);
      break;
    case RequestType::Delete:
      backend_->DeletePassword(service, callback);
      break;
  }

}

void CredentialsManager::RequestFinished(const Request &request, const CredentialsResult &credentials_result) {

  if (credentials_result.status == CredentialsResult::Status::Error) {
    switch (request.type) {
      case RequestType::Read:
        qLog(Error) << "Failed to read password for" << request.reply->service() << "from" << backend_->name() << credentials_result.error;
        break;
      case RequestType::Save:
        qLog(Error) << "Failed to save password for" << request.reply->service() << "to" << backend_->name() << credentials_result.error;
        break;
      case RequestType::Delete:
        qLog(Error) << "Failed to delete password for" << request.reply->service() << "from" << backend_->name() << credentials_result.error;
        break;
    }
  }

  // In Auto mode, the settings file is used when no secure backend is available, a password not found in a secure backend which is available later is moved from the settings file to it.
  if (request.type == RequestType::Read && credentials_result.status == CredentialsResult::Status::NotFound && backend_type_ == BackendType::Auto && current_backend_type_ != BackendType::Settings) {
    MovePasswordFromSettings(request);
    return;
  }

  // Moving a password from the settings file can fail after it was saved in the secure backend, when the backend can't be remembered or the password can't be deleted from the settings file.
  // So the copy in the settings file is deleted when the password is read from the secure backend later, otherwise the unencrypted copy would be kept.
  // Passwords are only moved in Auto mode, with a selected backend the copy can be saved there by the user, so a read doesn't delete it.
  if (request.type == RequestType::Read && credentials_result.success() && backend_type_ == BackendType::Auto && current_backend_type_ != BackendType::Settings && !auto_backend_unavailable_ && !BackendChanged()) {
    DeleteMovedPasswordFromSettings(request, credentials_result);
    return;
  }

  // A password which was not moved from the settings file yet is deleted there too when it's saved or deleted in a secure backend.
  // Otherwise a deleted password would be moved back when it's read, and an old password would be used when no secure backend is available, also after selecting Auto mode later.
  if ((request.type == RequestType::Save || request.type == RequestType::Delete) && credentials_result.success() && current_backend_type_ != BackendType::Settings) {
    DeletePasswordFromSettings(request, credentials_result);
    return;
  }

  FinishRequest(request, credentials_result, credentials_result.success() && request.type != RequestType::Delete);

}

// Finishes the request, password_in_backend is true when the password is stored in the current backend.
void CredentialsManager::FinishRequest(const Request &request, const CredentialsResult &credentials_result, const bool password_in_backend) {

  // In Auto mode, a different backend can be detected on the next start, for example when the desktop is not detected, then the stored passwords would look missing.
  // So the backend which stored or returned a password is saved, and used first on the next start.
  // It's also saved with a selected backend, which can fall back to another backend when it's not available, so the backend which stores the passwords is used when Auto is selected later.
  // The settings file is not saved, so a secure backend is used again when it's available.
  // When the remembered backend was not available, it's kept, since it's usually only temporarily unavailable, and the passwords are stored there.
  // When the settings were changed while the request was running, the backend selected since is kept, the backend of the request is not used anymore.
  // A save in Auto mode fails when the backend couldn't be remembered, so the settings pages save the password again, the password is still returned by a read.
  // With a selected backend, the remembered backend is only used when Auto is selected later, so the save doesn't fail.
  if (password_in_backend && !BackendChanged() && !auto_backend_unavailable_ && current_backend_type_ != BackendType::Settings && !RememberCurrentBackend() && request.type == RequestType::Save && backend_type_ == BackendType::Auto) {
    request.reply->Finish(RememberBackendError());
  }
  else {
    request.reply->Finish(credentials_result);
  }

  // Start the next request after the backend has returned from the callback.
  request_running_ = false;
  QMetaObject::invokeMethod(this, &CredentialsManager::StartNextRequest, Qt::QueuedConnection);

}

// Saves the current backend as the backend which stores the passwords, returns false when it couldn't be written to the settings file.
bool CredentialsManager::RememberCurrentBackend() {

  if (current_backend_type_ == auto_backend_type_ && !auto_backend_unsaved_) return true;

  auto_backend_type_ = current_backend_type_;
  Settings s;
  s.beginGroup(kSettingsGroup);
  s.setValue(kAutoBackend, BackendToString(auto_backend_type_));
  s.endGroup();
  // Write it now, since a password can be deleted from the settings file after this, which relies on it.
  s.sync();
  auto_backend_unsaved_ = s.status() != QSettings::NoError;

  if (auto_backend_unsaved_) {
    qLog(Error) << "Failed to remember" << BackendToString(auto_backend_type_) << "as the backend which stores the passwords";
  }

  return !auto_backend_unsaved_;

}

// The error of a save which stored the password, but the backend which stores it couldn't be remembered, so the save is tried again.
CredentialsResult CredentialsManager::RememberBackendError() {

  return CredentialsResult::Error(u"Failed to write the credentials backend to the settings file."_s);

}

// Reads a password not found in a secure backend in Auto mode from the settings file, and moves it to the secure backend.
void CredentialsManager::MovePasswordFromSettings(const Request &request) {

  other_backend_ = CreateBackend(BackendType::Settings);
  other_backend_->ReadPassword(request.reply->service(), [this, request](const CredentialsResult &settings_result) {
    // Handle the result after the backend has returned from the callback, since the backend is deleted.
    QMetaObject::invokeMethod(this, [this, request, settings_result]() { SettingsPasswordRead(request, settings_result); }, Qt::QueuedConnection);
  });

}

void CredentialsManager::SettingsPasswordRead(const Request &request, const CredentialsResult &settings_result) {

  // The error is returned when the settings file can't be read, so it's not handled like a missing password.
  if (!settings_result.success()) {
    other_backend_.reset();
    FinishRequest(request, settings_result.status == CredentialsResult::Status::Error ? settings_result : CredentialsResult::NotFound(), false);
    return;
  }

  // The password is not moved to a backend which is only used because the remembered backend is not available.
  // It's also not moved when the selected backend was changed while the request was running, the backend of the request is not used anymore, the password is moved by the next request.
  if (auto_backend_unavailable_ || BackendChanged()) {
    other_backend_.reset();
    FinishRequest(request, settings_result, false);
    return;
  }

  backend_->SavePassword(request.reply->service(), settings_result.password, [this, request, settings_result](const CredentialsResult &save_result) {
    QMetaObject::invokeMethod(this, [this, request, settings_result, save_result]() { SettingsPasswordSaved(request, settings_result, save_result); }, Qt::QueuedConnection);
  });

}

void CredentialsManager::SettingsPasswordSaved(const Request &request, const CredentialsResult &settings_result, const CredentialsResult &save_result) {

  // The password is still returned when it can't be moved, it stays in the settings file.
  if (!save_result.success()) {
    qLog(Error) << "Failed to move password for" << request.reply->service() << "from the settings file to" << backend_->name() << save_result.error;
    other_backend_.reset();
    FinishRequest(request, settings_result, false);
    return;
  }

  // The copy in the settings file is kept when the selected backend was changed while the password was saved, since the backend of the request is not used anymore.
  if (BackendChanged()) {
    other_backend_.reset();
    FinishRequest(request, settings_result, false);
    return;
  }

  // The backend is remembered before the password is deleted from the settings file, so the password is found on the next start, also when Strawberry exits before the request is finished.
  // The password is kept in the settings file when the backend can't be remembered.
  if (!RememberCurrentBackend()) {
    other_backend_.reset();
    FinishRequest(request, settings_result, false);
    return;
  }

  qLog(Info) << "Moved password for" << request.reply->service() << "from the settings file to" << backend_->name();

  other_backend_->DeletePassword(request.reply->service(), [this, request, settings_result](const CredentialsResult &delete_result) {
    QMetaObject::invokeMethod(this, [this, request, settings_result, delete_result]() { SettingsPasswordDeleted(request, settings_result, delete_result); }, Qt::QueuedConnection);
  });

}

void CredentialsManager::SettingsPasswordDeleted(const Request &request, const CredentialsResult &settings_result, const CredentialsResult &delete_result) {

  if (!delete_result.success()) {
    qLog(Error) << "Failed to delete password for" << request.reply->service() << "from the settings file" << delete_result.error;
  }

  // The selected backend can be changed while the password is deleted, then the password is saved in the settings file again, since the backend it was moved to is not used anymore.
  // It's also saved when deleting it returned an error, since the password can be deleted anyway, for example when only a system settings file can't be read.
  if (OtherBackendSelected()) {
    other_backend_->SavePassword(request.reply->service(), settings_result.password, [this, request, settings_result](const CredentialsResult &restore_result) {
      QMetaObject::invokeMethod(this, [this, request, settings_result, restore_result]() {
        if (!restore_result.success()) {
          qLog(Error) << "Failed to save password for" << request.reply->service() << "to the settings file again" << restore_result.error;
        }
        other_backend_.reset();
        FinishRequest(request, settings_result, false);
      }, Qt::QueuedConnection);
    });
    return;
  }

  other_backend_.reset();
  FinishRequest(request, settings_result, true);

}

// Deletes a password read from a secure backend from the settings file, when moving it from there failed before.
void CredentialsManager::DeleteMovedPasswordFromSettings(const Request &request, const CredentialsResult &credentials_result) {

  other_backend_ = CreateBackend(BackendType::Settings);
  other_backend_->ReadPassword(request.reply->service(), [this, request, credentials_result](const CredentialsResult &settings_result) {
    // Handle the result after the backend has returned from the callback, since the backend is deleted.
    QMetaObject::invokeMethod(this, [this, request, credentials_result, settings_result]() { MovedSettingsPasswordRead(request, credentials_result, settings_result); }, Qt::QueuedConnection);
  });

}

void CredentialsManager::MovedSettingsPasswordRead(const Request &request, const CredentialsResult &credentials_result, const CredentialsResult &settings_result) {

  // Only the same password is deleted, the password in the settings file was already saved in the secure backend then.
  if (!settings_result.success() || settings_result.password != credentials_result.password) {
    other_backend_.reset();
    FinishRequest(request, credentials_result, true);
    return;
  }

  // Finish moving the password, the backend is remembered before the password is deleted from the settings file.
  SettingsPasswordSaved(request, settings_result, CredentialsResult::Success());

}

// Deletes a password saved or deleted in a secure backend from the settings file.
void CredentialsManager::DeletePasswordFromSettings(const Request &request, const CredentialsResult &credentials_result) {

  // The settings file is not changed by a save when the selected backend was changed while the request was running, the backend of the request is not used anymore, and the settings file can be used by the backend selected since.
  // A deleted password is deleted from the settings file anyway, since it's deleted from all backends.
  if (request.type == RequestType::Save && BackendChanged()) {
    FinishRequest(request, credentials_result, false);
    return;
  }

  // The password is read first, so it can be saved in the settings file again when the selected backend is changed while it's deleted.
  other_backend_ = CreateBackend(BackendType::Settings);
  other_backend_->ReadPassword(request.reply->service(), [this, request, credentials_result](const CredentialsResult &settings_result) {
    // Handle the result after the backend has returned from the callback, since the backend is deleted.
    QMetaObject::invokeMethod(this, [this, request, credentials_result, settings_result]() { OldSettingsPasswordRead(request, credentials_result, settings_result); }, Qt::QueuedConnection);
  });

}

void CredentialsManager::OldSettingsPasswordRead(const Request &request, const CredentialsResult &credentials_result, const CredentialsResult &settings_result) {

  if (settings_result.status == CredentialsResult::Status::NotFound) {
    other_backend_.reset();
    FinishRequest(request, credentials_result, request.type != RequestType::Delete);
    return;
  }

  // A save fails when the old password can't be read, since it can't be saved in the settings file again when the selected backend is changed while it's deleted, the settings file is cleaned up when it's saved again.
  // A deleted password is deleted from the settings file anyway, since it's not saved there again.
  if (request.type == RequestType::Save && settings_result.status == CredentialsResult::Status::Error) {
    qLog(Error) << "Failed to read password for" << request.reply->service() << "from the settings file" << settings_result.error;
    other_backend_.reset();
    FinishRequest(request, settings_result, true);
    return;
  }

  if (request.type == RequestType::Save && BackendChanged()) {
    other_backend_.reset();
    FinishRequest(request, credentials_result, false);
    return;
  }

  // The backend which stores the saved password is remembered before the old password is deleted from the settings file, so the password is found on the next start, also when Strawberry exits before the request is finished.
  // The old password is kept in the settings file when the backend can't be remembered.
  if (request.type == RequestType::Save && !auto_backend_unavailable_ && !RememberCurrentBackend()) {
    other_backend_.reset();
    FinishRequest(request, RememberBackendError(), false);
    return;
  }

  other_backend_->DeletePassword(request.reply->service(), [this, request, credentials_result, settings_result](const CredentialsResult &delete_result) {
    QMetaObject::invokeMethod(this, [this, request, credentials_result, settings_result, delete_result]() { OldSettingsPasswordDeleted(request, credentials_result, settings_result, delete_result); }, Qt::QueuedConnection);
  });

}

void CredentialsManager::OldSettingsPasswordDeleted(const Request &request, const CredentialsResult &credentials_result, const CredentialsResult &settings_result, const CredentialsResult &delete_result) {

  if (!delete_result.success()) {
    qLog(Error) << "Failed to delete password for" << request.reply->service() << "from the settings file" << delete_result.error;
  }

  // The selected backend can be changed while the password is deleted after a save, then the password is saved in the settings file again, since the backend of the request is not used anymore.
  // It's also saved when deleting it returned an error, see SettingsPasswordDeleted(), the save still fails then.
  if (request.type == RequestType::Save && settings_result.success() && OtherBackendSelected()) {
    other_backend_->SavePassword(request.reply->service(), settings_result.password, [this, request, credentials_result, delete_result](const CredentialsResult &restore_result) {
      QMetaObject::invokeMethod(this, [this, request, credentials_result, delete_result, restore_result]() {
        // The save fails when the password can't be saved in the settings file again, so the settings pages save it again.
        if (!restore_result.success()) {
          qLog(Error) << "Failed to save password for" << request.reply->service() << "to the settings file again" << restore_result.error;
        }
        other_backend_.reset();
        FinishRequest(request, !restore_result.success() ? restore_result : !delete_result.success() ? delete_result : credentials_result, false);
      }, Qt::QueuedConnection);
    });
    return;
  }

  // A deleted password still in the settings file would be moved back when it's read, and an old password would be used when the secure backend is not available, so saving and deleting fails.
  // The saved password is in the secure backend, the settings file is cleaned up when it's saved again.
  if (!delete_result.success()) {
    other_backend_.reset();
    FinishRequest(request, delete_result, request.type != RequestType::Delete);
    return;
  }

  other_backend_.reset();
  FinishRequest(request, credentials_result, request.type != RequestType::Delete);

}

void CredentialsManager::InitializeBackend() {

  backend_state_ = BackendState::Initializing;
  auto_backend_unavailable_ = false;

  // Try the backend selected in the settings first, or in Auto mode the backend which stored passwords before, then detect a backend automatically.
  candidate_backend_types_.clear();
  if (preferred_backend_type() != BackendType::Auto) {
    candidate_backend_types_ << preferred_backend_type();
  }
  const QList<BackendType> auto_backend_types = AutoBackendTypes();
  for (const BackendType backend_type : auto_backend_types) {
    if (!candidate_backend_types_.contains(backend_type)) {
      candidate_backend_types_ << backend_type;
    }
  }

  CheckNextBackend();

}

void CredentialsManager::CheckNextBackend() {

  while (!candidate_backend_types_.isEmpty()) {
    const BackendType backend_type = candidate_backend_types_.takeFirst();
    candidate_backend_type_ = backend_type;
    candidate_backend_is_selected_ = preferred_backend_type() != BackendType::Auto && backend_type == preferred_backend_type();
    candidate_backend_ = CreateBackend(backend_type);
    if (!candidate_backend_) {
      if (candidate_backend_is_selected_) {
        if (backend_type_ == BackendType::Auto) {
          // The remembered backend is kept like when it's not available, since the passwords are stored there, for example when Strawberry was built without it.
          auto_backend_unavailable_ = true;
          qLog(Warning) << "Credentials backend" << BackendToString(backend_type) << "which stored passwords before is not supported, trying to detect a backend automatically, passwords stored in it are not available, and passwords can't be saved or deleted until another backend is selected.";
        }
        else {
          qLog(Warning) << "Credentials backend" << BackendToString(backend_type) << "is not supported, trying to detect a backend automatically.";
        }
      }
      continue;
    }
    candidate_backend_->CheckAvailable([this](const bool available) {
      // Handle the result after the backend has returned from the callback, since the backend might be deleted.
      QMetaObject::invokeMethod(this, [this, available]() { BackendChecked(available); }, Qt::QueuedConnection);
    });
    return;
  }

  // The settings backend is always available, so this should not happen.
  backend_ = CreateBackend(BackendType::Settings);
  current_backend_type_ = BackendType::Settings;
  BackendReady();

}

void CredentialsManager::BackendChecked(const bool available) {

  if (available) {
    backend_ = std::move(candidate_backend_);
    current_backend_type_ = candidate_backend_type_;
    BackendReady();
    return;
  }

  if (candidate_backend_is_selected_) {
    if (backend_type_ == BackendType::Auto) {
      auto_backend_unavailable_ = true;
      qLog(Warning) << "Credentials backend" << candidate_backend_->name() << "which stored passwords before is not available, trying to detect a backend automatically, passwords stored in it are not available, and passwords can't be saved or deleted until it's available.";
    }
    else {
      qLog(Warning) << "Credentials backend" << candidate_backend_->name() << "is not available, trying to detect a backend automatically.";
    }
  }

  candidate_backend_.reset();
  CheckNextBackend();

}

void CredentialsManager::BackendReady() {

  candidate_backend_types_.clear();
  backend_state_ = BackendState::Ready;

  if (backend_->secure()) {
    qLog(Info) << "Using credentials backend" << backend_->name();
  }
  else if (backend_type_ == BackendType::Settings) {
    qLog(Warning) << "Using the settings file for storing passwords, passwords are not stored securely.";
  }
  else {
    qLog(Warning) << "No secure credentials backend is available, passwords will be stored in the settings file.";
  }

  StartNextRequest();

}
