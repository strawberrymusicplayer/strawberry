/*
 * Strawberry Music Player
 * Copyright 2018-2027, Jonas Kvinge <jonas@jkvinge.net>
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
#include <QByteArray>
#include <QString>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QMessageBox>
#include <QEvent>

#include "includes/shared_ptr.h"
#include "settings.h"
#include "settingsdialog.h"
#include "tidalsettingspage.h"
#include "ui_tidalsettingspage.h"
#include "constants/tidalsettings.h"
#include "core/iconloader.h"
#include "tidal/tidalservice.h"
#include "widgets/loginstatewidget.h"

using namespace Qt::Literals::StringLiterals;
using namespace TidalSettings;

TidalSettingsPage::TidalSettingsPage(SettingsDialog *dialog, const SharedPtr<StreamingServices> streaming_services, QWidget *parent)
    : StreamingSettingsPage(dialog, streaming_services, Song::Source::Tidal, parent),
      ui_(new Ui::TidalSettingsPage) {

  ui_->setupUi(this);
  setWindowIcon(IconLoader::Load(u"tidal"_s, true, 0, 32));

  QObject::connect(ui_->checkbox_use_custom_client_id, &QCheckBox::toggled, ui_->client_id, &QLineEdit::setEnabled);
  QObject::connect(ui_->checkbox_use_custom_client_id, &QCheckBox::toggled, ui_->label_client_id, &QLabel::setEnabled);

  QObject::connect(ui_->button_login, &QPushButton::clicked, this, &TidalSettingsPage::LoginClicked);
  QObject::connect(ui_->login_state, &LoginStateWidget::LogoutClicked, this, &TidalSettingsPage::LogoutClicked);

  if (dialog) dialog->installEventFilter(this);

  ui_->quality->addItem(u"Low"_s, u"LOW"_s);
  ui_->quality->addItem(u"High"_s, u"HIGH"_s);
  ui_->quality->addItem(u"Lossless"_s, u"LOSSLESS"_s);
  ui_->quality->addItem(u"Hi resolution"_s, u"HI_RES"_s);
  ui_->quality->addItem(u"Hi resolution lossless"_s, u"HI_RES_LOSSLESS"_s);

  ui_->coversize->addItem(u"160x160"_s, u"160x160"_s);
  ui_->coversize->addItem(u"320x320"_s, u"320x320"_s);
  ui_->coversize->addItem(u"640x640"_s, u"640x640"_s);
  ui_->coversize->addItem(u"750x750"_s, u"750x750"_s);
  ui_->coversize->addItem(u"1280x1280"_s, u"1280x1280"_s);

  ui_->streamurl->addItem(u"streamurl"_s, static_cast<int>(StreamUrlMethod::StreamUrl));
  ui_->streamurl->addItem(u"urlpostpaywall"_s, static_cast<int>(StreamUrlMethod::UrlPostPaywall));
  ui_->streamurl->addItem(u"playbackinfopostpaywall"_s, static_cast<int>(StreamUrlMethod::PlaybackInfoPostPaywall));
  ui_->streamurl->addItem(u"playbackinfo"_s, static_cast<int>(StreamUrlMethod::PlaybackInfo));

  InitStreamingService(QList<QWidget*>() << ui_->button_login << ui_->login_state);

}

TidalSettingsPage::~TidalSettingsPage() { delete ui_; }

void TidalSettingsPage::ConnectService(StreamingService *service) {

  QObject::connect(service, &StreamingService::LoginFailure, this, &TidalSettingsPage::LoginFailure);
  QObject::connect(service, &StreamingService::LoginSuccess, this, &TidalSettingsPage::LoginSuccess);

}

void TidalSettingsPage::ServiceChanged() {

  UpdateLoginState();

}

void TidalSettingsPage::UpdateLoginState() {

  const SharedPtr<TidalService> tidal_service = service<TidalService>();
  ui_->login_state->SetLoggedIn(tidal_service && tidal_service->authenticated() ? LoginStateWidget::State::LoggedIn : LoginStateWidget::State::LoggedOut);

}

void TidalSettingsPage::showEvent(QShowEvent *e) {

  UpdateLoginState();
  SettingsPage::showEvent(e);

}

void TidalSettingsPage::Load() {

  Settings s;
  s.beginGroup(kSettingsGroup);
  ui_->enable->setChecked(s.value(kEnabled, kDefaultEnabled).toBool());
  const QString client_id = s.value(kClientId).toString();
  ui_->client_id->setText(client_id);
  if (TidalService::HasCompiledCredentials()) {
    ui_->checkbox_use_custom_client_id->setVisible(true);
    const bool use_custom_client_id = s.value(kUseCustomClientId, !client_id.isEmpty()).toBool();
    ui_->checkbox_use_custom_client_id->setChecked(use_custom_client_id);
    ui_->client_id->setEnabled(use_custom_client_id);
    ui_->label_client_id->setEnabled(use_custom_client_id);
  }
  else {
    ui_->checkbox_use_custom_client_id->setVisible(false);
    ui_->client_id->setEnabled(true);
    ui_->label_client_id->setEnabled(true);
  }
  ComboBoxLoadFromSettings(s, ui_->quality, QLatin1String(kQuality), QLatin1String(kDefaultQuality));
  ui_->searchdelay->setValue(s.value(kSearchDelay, kDefaultSearchDelay).toInt());
  ui_->artistssearchlimit->setValue(s.value(kArtistsSearchLimit, kDefaultArtistsSearchLimit).toInt());
  ui_->albumssearchlimit->setValue(s.value(kAlbumsSearchLimit, kDefaultAlbumsSearchLimit).toInt());
  ui_->songssearchlimit->setValue(s.value(kSongsSearchLimit, kDefaultSongsSearchLimit).toInt());
  ui_->checkbox_fetchalbums->setChecked(s.value(kFetchAlbums, kDefaultFetchAlbums).toBool());
  ui_->checkbox_download_album_covers->setChecked(s.value(kDownloadAlbumCovers, kDefaultDownloadAlbumCovers).toBool());
  ComboBoxLoadFromSettings(s, ui_->coversize, QLatin1String(kCoverSize), QLatin1String(kDefaultCoverSize));
  ui_->streamurl->setCurrentIndex(ui_->streamurl->findData(s.value(kStreamUrl, static_cast<int>(kDefaultStreamUrl)).toInt()));
  ui_->checkbox_album_explicit->setChecked(s.value(kAlbumExplicit, kDefaultAlbumExplicit).toBool());
  ui_->checkbox_remove_remastered->setChecked(s.value(kRemoveRemastered, kDefaultRemoveRemastered).toBool());
  ui_->checkbox_show_search_album_quality->setChecked(s.value(kShowSearchAlbumQuality, kDefaultShowSearchAlbumQuality).toBool());
  s.endGroup();

  const SharedPtr<TidalService> tidal_service = service<TidalService>();
  if (tidal_service && tidal_service->authenticated()) {
    ui_->login_state->SetLoggedIn(LoginStateWidget::State::LoggedIn);
  }

  Init(ui_->layout_tidalsettingspage->parentWidget());

  if (!Settings().childGroups().contains(QLatin1String(kSettingsGroup))) set_changed();

}

void TidalSettingsPage::Save() {

  Settings s;
  s.beginGroup(kSettingsGroup);
  s.setValue(kEnabled, ui_->enable->isChecked());
  s.setValue(kClientId, ui_->client_id->text());
  s.setValue(kUseCustomClientId, ui_->checkbox_use_custom_client_id->isChecked());
  s.setValue(kQuality, ui_->quality->currentData().toString());
  s.setValue(kSearchDelay, ui_->searchdelay->value());
  s.setValue(kArtistsSearchLimit, ui_->artistssearchlimit->value());
  s.setValue(kAlbumsSearchLimit, ui_->albumssearchlimit->value());
  s.setValue(kSongsSearchLimit, ui_->songssearchlimit->value());
  s.setValue(kFetchAlbums, ui_->checkbox_fetchalbums->isChecked());
  s.setValue(kDownloadAlbumCovers, ui_->checkbox_download_album_covers->isChecked());
  s.setValue(kCoverSize, ui_->coversize->currentData().toString());
  s.setValue(kStreamUrl, ui_->streamurl->currentData().toInt());
  s.setValue(kAlbumExplicit, ui_->checkbox_album_explicit->isChecked());
  s.setValue(kRemoveRemastered, ui_->checkbox_remove_remastered->isChecked());
  s.setValue(kShowSearchAlbumQuality, ui_->checkbox_show_search_album_quality->isChecked());
  s.endGroup();

}

// The client ID shown is saved and loaded into the service first, since the session is saved by the login even if the dialog is cancelled, and can only be refreshed with the client ID it was granted for.
void TidalSettingsPage::LoginClicked() {

  // When not using a custom client ID, ui_->client_id is intentionally left blank (see Load()) - fall back to the compiled-in default rather than treating that as "missing". Mirrors TidalService::ReloadSettings()'s own use_custom_client_id logic.
  const bool use_custom_client_id = !TidalService::HasCompiledCredentials() || ui_->checkbox_use_custom_client_id->isChecked();
  const QString client_id = use_custom_client_id ? ui_->client_id->text() : TidalService::CompiledClientId();

  if (client_id.isEmpty()) {
    QMessageBox::critical(this, tr("Configuration incomplete"), tr("Missing Tidal client ID."));
    return;
  }

  const SharedPtr<TidalService> tidal_service = service<TidalService>();
  if (!tidal_service) return;

  Settings s;
  s.beginGroup(kSettingsGroup);
  s.setValue(kClientId, ui_->client_id->text());
  s.setValue(kUseCustomClientId, ui_->checkbox_use_custom_client_id->isChecked());
  s.endGroup();
  tidal_service->ReloadSettings();

  ui_->button_login->setEnabled(false);
  tidal_service->StartAuthorization();

}

bool TidalSettingsPage::eventFilter(QObject *object, QEvent *event) {

  if (object == dialog() && event->type() == QEvent::Enter) {
    ui_->button_login->setEnabled(service_running());
  }

  return SettingsPage::eventFilter(object, event);

}

void TidalSettingsPage::LogoutClicked() {

  if (const SharedPtr<TidalService> tidal_service = service<TidalService>()) {
    tidal_service->ClearSession();
  }
  ui_->button_login->setEnabled(service_running());
  ui_->login_state->SetLoggedIn(LoginStateWidget::State::LoggedOut);

}

void TidalSettingsPage::LoginSuccess() {

  if (!isVisible()) return;
  ui_->login_state->SetLoggedIn(LoginStateWidget::State::LoggedIn);
  ui_->button_login->setEnabled(service_running());

}

void TidalSettingsPage::LoginFailure(const QString &failure_reason) {

  if (!isVisible()) return;
  QMessageBox::warning(this, tr("Authentication failed"), failure_reason);
  ui_->button_login->setEnabled(service_running());

}
