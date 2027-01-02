/*
 * Strawberry Music Player
 * Copyright 2019-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QObject>
#include <QVariant>
#include <QByteArray>
#include <QString>
#include <QUrl>
#include <QCheckBox>
#include <QLineEdit>
#include <QPushButton>
#include <QMessageBox>
#include <QEvent>

#include "includes/shared_ptr.h"
#include "settings.h"
#include "settingsdialog.h"
#include "subsonicsettingspage.h"
#include "ui_subsonicsettingspage.h"
#include "core/iconloader.h"
#include "subsonic/subsonicservice.h"
#include "credentialsmanager/credentialsmanager.h"
#include "credentialsmanager/credentialsresult.h"
#include "constants/subsonicsettings.h"

using namespace SubsonicSettings;

SubsonicSettingsPage::SubsonicSettingsPage(SettingsDialog *dialog, const SharedPtr<StreamingServices> streaming_services, const SharedPtr<CredentialsManager> credentials_manager, QWidget *parent)
    : StreamingSettingsPage(dialog, streaming_services, Song::Source::Subsonic, parent),
      ui_(new Ui::SubsonicSettingsPage),
      credentials_manager_(credentials_manager),
      password_save_failed_(false),
      password_deleted_(false) {

  ui_->setupUi(this);
  setWindowIcon(IconLoader::Load(QStringLiteral("subsonic"), true, 0, 32));

  QObject::connect(ui_->button_test, &QPushButton::clicked, this, &SubsonicSettingsPage::TestClicked);
  QObject::connect(ui_->button_deletesongs, &QPushButton::clicked, this, &SubsonicSettingsPage::DeleteSongsClicked);
  QObject::connect(ui_->checkbox_download_album_covers, &QCheckBox::toggled, this, &SubsonicSettingsPage::CheckboxDownloadAlbumCoversToggled);

  if (dialog) dialog->installEventFilter(this);

  ui_->checkbox_http2->show();

  InitStreamingService(QList<QWidget*>() << ui_->button_test << ui_->button_deletesongs);

}

void SubsonicSettingsPage::ConnectService(StreamingService *service) {

  SubsonicService *subsonic_service = qobject_cast<SubsonicService*>(service);
  if (!subsonic_service) return;

  QObject::connect(subsonic_service, &SubsonicService::TestFailure, this, &SubsonicSettingsPage::TestFailure);
  QObject::connect(subsonic_service, &SubsonicService::TestSuccess, this, &SubsonicSettingsPage::TestSuccess);

}

void SubsonicSettingsPage::DeleteSongsClicked() {

  if (const SharedPtr<SubsonicService> subsonic_service = service<SubsonicService>()) {
    subsonic_service->DeleteSongs();
  }

}

SubsonicSettingsPage::~SubsonicSettingsPage() { delete ui_; }

void SubsonicSettingsPage::Load() {

  Settings s;
  s.beginGroup(kSettingsGroup);
  ui_->enable->setChecked(s.value(kEnabled, kDefaultEnabled).toBool());
  ui_->server_url->setText(s.value(kUrl).toString());
  ui_->username->setText(s.value(kUsername).toString());

  // A read which is still pending when another backend was selected is kept, the password is copied to the new backend when it's finished, see ReadPasswordFinished().
  const bool keep_password_read = read_password_reply_ && (loaded_password_backend_ != CredentialsManager::BackendSelection() || !previous_backend_password_.isEmpty()) && !s.contains(kPassword);
  if (!keep_password_read) {
    previous_backend_password_.clear();
    if (read_password_reply_) {
      QObject::disconnect(&*read_password_reply_, nullptr, this, nullptr);
      read_password_reply_.reset();
    }
  }

  loaded_password_.clear();
  // A pending save writes to the backend which was selected when it was started, so the password is saved again when another backend was selected since.
  if (!save_password_reply_ && !keep_password_read) loaded_password_backend_ = CredentialsManager::BackendSelection();
  if (s.contains(kPassword)) {
    // The password was not migrated to the credentials manager yet.
    loaded_password_ = QString::fromUtf8(QByteArray::fromBase64(s.value(kPassword).toByteArray()));
    if (!loaded_password_.isEmpty()) password_deleted_ = false;
  }
  else if (save_password_reply_) {
    // The password is still being written, it's written again on the next save if writing it fails.
    loaded_password_ = saving_password_;
  }
  else if (!keep_password_read && !ui_->username->text().isEmpty()) {
    // Only read the password when Subsonic is configured, since reading it can show a keyring password prompt.
    read_password_server_url_ = QUrl(ui_->server_url->text());
    read_password_username_ = ui_->username->text();
    StartPasswordRead();
  }
  // Show the password that failed to be written, also when reading the password fails, it's written again on the next save.
  // A password which is still being written is newer, it's shown instead.
  ui_->password->setText(password_save_failed_ && !save_password_reply_ ? unsaved_password_ : loaded_password_);

  ui_->checkbox_http2->setChecked(s.value(kHTTP2, kDefaultHTTP2).toBool());
  ui_->checkbox_verify_certificate->setChecked(s.value(kVerifyCertificate, kDefaultVerifyCertificate).toBool());
  ui_->checkbox_download_album_covers->setChecked(s.value(kDownloadAlbumCovers, kDefaultDownloadAlbumCovers).toBool());
  ui_->checkbox_use_album_id_for_album_covers->setChecked(s.value(kUseAlbumIdForAlbumCovers, kDefaultUseAlbumIdForAlbumCovers).toBool());
  ui_->checkbox_server_scrobbling->setChecked(s.value(kServerSideScrobbling, kDefaultServerSideScrobbling).toBool());

  const AuthMethod auth_method = static_cast<AuthMethod>(s.value(kAuthMethod, static_cast<int>(kDefaultAuthMethod)).toInt());
  switch (auth_method) {
    case AuthMethod::Hex:
      ui_->auth_method_hex->setChecked(true);
      break;
    case AuthMethod::MD5:
      ui_->auth_method_md5->setChecked(true);
      break;
  }

  ui_->checkbox_use_album_id_for_album_covers->setEnabled(ui_->checkbox_download_album_covers->isChecked());

  s.endGroup();

  Init(ui_->layout_subsonicsettingspage->parentWidget());

  if (!Settings().childGroups().contains(QLatin1String(kSettingsGroup))) set_changed();

}

void SubsonicSettingsPage::Save() {

  Settings s;
  s.beginGroup(kSettingsGroup);
  s.setValue(kEnabled, ui_->enable->isChecked());
  const QString server_url = ui_->server_url->text().trimmed();
  s.setValue(kUrl, ServerUrlValue(QUrl(server_url), server_url));
  s.setValue(kUsername, ui_->username->text());

  // Requests are run in order, so the service reads the new password when it reloads the settings after this.
  // Write the password when it was changed, or when writing it failed before, the password field shows the password that failed to be written until it's edited.
  const QString password = ui_->password->text();
  const bool password_changed = password != loaded_password_ || PasswordBackendChanged();
  if (password_changed || password_save_failed_ || s.contains(kPassword)) {
    SavePassword(password);
  }

  s.setValue(kHTTP2, ui_->checkbox_http2->isChecked());
  s.setValue(kVerifyCertificate, ui_->checkbox_verify_certificate->isChecked());
  s.setValue(kDownloadAlbumCovers, ui_->checkbox_download_album_covers->isChecked());
  s.setValue(kUseAlbumIdForAlbumCovers, ui_->checkbox_use_album_id_for_album_covers->isChecked());
  s.setValue(kServerSideScrobbling, ui_->checkbox_server_scrobbling->isChecked());
  if (ui_->auth_method_hex->isChecked()) {
    s.setValue(kAuthMethod, static_cast<int>(AuthMethod::Hex));
  }
  else {
    s.setValue(kAuthMethod, static_cast<int>(AuthMethod::MD5));
  }

  ui_->checkbox_use_album_id_for_album_covers->setEnabled(ui_->checkbox_download_album_covers->isChecked());

  s.endGroup();

}

void SubsonicSettingsPage::StartPasswordRead() {

  loaded_password_backend_ = CredentialsManager::BackendSelection();
  read_password_reply_ = credentials_manager_->ReadPasswordAsync(QLatin1String(kCredentialsService));
  QObject::connect(&*read_password_reply_, &CredentialsReply::Finished, this, &SubsonicSettingsPage::ReadPasswordFinished);

}

void SubsonicSettingsPage::SavePassword(const QString &password) {

  previous_backend_password_.clear();
  // A pending read would finish with the old password and overwrite the new one.
  if (read_password_reply_) {
    QObject::disconnect(&*read_password_reply_, nullptr, this, nullptr);
    read_password_reply_.reset();
  }
  if (save_password_reply_) {
    QObject::disconnect(&*save_password_reply_, nullptr, this, nullptr);
  }
  // The password from the settings file is not migrated yet, the service migrates it again when it reloads the settings, which would overwrite the new password.
  // So it's replaced with the new password, and removed when the new password is saved.
  Settings s;
  s.beginGroup(kSettingsGroup);
  if (s.contains(kPassword)) {
    s.setValue(kPassword, password.toUtf8().toBase64());
  }
  s.endGroup();
  saving_password_ = password;
  password_deleted_ = password.isEmpty();
  save_password_reply_ = credentials_manager_->SavePasswordAsync(QLatin1String(kCredentialsService), password);
  QObject::connect(&*save_password_reply_, &CredentialsReply::Finished, this, &SubsonicSettingsPage::SavePasswordFinished);
  loaded_password_ = password;
  loaded_password_backend_ = CredentialsManager::BackendSelection();

}

void SubsonicSettingsPage::ReadPasswordFinished() {

  if (!read_password_reply_ || sender() != &*read_password_reply_) return;

  const CredentialsResult result = read_password_reply_->result();
  read_password_reply_.reset();

  // Don't overwrite a password the user started typing while the password was being read, or the password that failed to be written.
  if (password_save_failed_ || ui_->password->text() != loaded_password_) {
    previous_backend_password_.clear();
    return;
  }

  // Another backend was selected while the password was read, the settings were saved without the password then.
  // The password is read from the new backend first, since a password which is already stored there is not replaced.
  if (loaded_password_backend_ != CredentialsManager::BackendSelection()) {
    if (result.success()) previous_backend_password_ = result.password;
    StartPasswordRead();
    return;
  }

  const QString previous_backend_password = previous_backend_password_;
  previous_backend_password_.clear();

  if (result.success()) {
    loaded_password_ = result.password;
    ui_->password->setText(loaded_password_);
    if (!loaded_password_.isEmpty()) password_deleted_ = false;
    return;
  }

  if (result.status != CredentialsResult::Status::NotFound || previous_backend_password.isEmpty()) return;

  // The password is not copied when the server or username was changed since, it belongs to the previous account.
  Settings s;
  s.beginGroup(kSettingsGroup);
  const bool account_changed = s.value(kUrl).toUrl() != read_password_server_url_ || s.value(kUsername).toString() != read_password_username_;
  s.endGroup();
  if (account_changed) return;

  ui_->password->setText(previous_backend_password);
  SavePassword(previous_backend_password);
  // The service read the password from the new backend before it was saved there, requests are run in order, so it reads the saved password now.
  if (const SharedPtr<SubsonicService> subsonic_service = service<SubsonicService>()) {
    subsonic_service->ReloadSettings();
  }

}

void SubsonicSettingsPage::SavePasswordFinished() {

  if (!save_password_reply_ || sender() != &*save_password_reply_) return;

  if (save_password_reply_->success()) {
    password_save_failed_ = false;
    unsaved_password_.clear();
    Settings s;
    s.beginGroup(kSettingsGroup);
    s.remove(kPassword);
    s.endGroup();
  }
  else {
    // Try to write the password again on the next save, also when it was removed and the password field is empty.
    password_save_failed_ = true;
    unsaved_password_ = saving_password_;
    set_changed();
    if (!exiting()) {
      QMessageBox::warning(this, tr("Failed to save password"), tr("Failed to save the Subsonic password: %1").arg(save_password_reply_->error()));
    }
  }

  save_password_reply_.reset();

}

bool SubsonicSettingsPage::IsChanged() const {

  return password_save_failed_ || PasswordBackendChanged();

}

bool SubsonicSettingsPage::PasswordBackendChanged() const {

  // The password is saved again when another credentials backend was selected since it was loaded, the behavior settings are saved before this.
  // A password deleted by this page is also deleted from the backend selected since, which can have an old password.
  return (!ui_->password->text().isEmpty() || password_deleted_) && loaded_password_backend_ != CredentialsManager::BackendSelection();

}

void SubsonicSettingsPage::CheckboxDownloadAlbumCoversToggled(bool enabled) {

  ui_->checkbox_use_album_id_for_album_covers->setEnabled(enabled);

}

void SubsonicSettingsPage::TestClicked() {

  if (ui_->server_url->text().isEmpty() || ui_->username->text().isEmpty() || ui_->password->text().isEmpty()) {
    QMessageBox::critical(this, tr("Configuration incomplete"), tr("Missing server url, username or password."));
    return;
  }

  QUrl server_url(ui_->server_url->text().trimmed());
  if (!server_url.isValid() || server_url.scheme().isEmpty() || server_url.host().isEmpty()) {
    QMessageBox::critical(this, tr("Configuration incorrect"), tr("Server URL is invalid."));
    return;
  }

  const SharedPtr<SubsonicService> subsonic_service = service<SubsonicService>();
  if (!subsonic_service) return;

  subsonic_service->SendPingWithCredentials(server_url, ui_->username->text(), ui_->password->text(), ui_->auth_method_hex->isChecked() ? AuthMethod::Hex : AuthMethod::MD5, ui_->checkbox_http2->isChecked(), ui_->checkbox_verify_certificate->isChecked());
  ui_->button_test->setEnabled(false);

}

bool SubsonicSettingsPage::eventFilter(QObject *object, QEvent *event) {

  if (object == dialog() && event->type() == QEvent::Enter) {
    ui_->button_test->setEnabled(service_running());
  }

  return SettingsPage::eventFilter(object, event);

}

void SubsonicSettingsPage::TestSuccess() {

  if (!isVisible()) return;
  ui_->button_test->setEnabled(service_running());

  QMessageBox::information(this, tr("Test successful!"), tr("Test successful!"));

}

void SubsonicSettingsPage::TestFailure(const QString &failure_reason) {

  if (!isVisible()) return;
  ui_->button_test->setEnabled(service_running());

  QMessageBox messagebox(QMessageBox::Warning, tr("Test failed!"), failure_reason, QMessageBox::Ok, this);
  messagebox.setTextFormat(Qt::RichText);
  messagebox.exec();

}
