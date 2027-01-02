/*
 * Strawberry Music Player
 * Copyright 2022-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <gst/gst.h>
#include <gst/pbutils/pbutils.h>

#include <QObject>
#include <QVariant>
#include <QByteArray>
#include <QString>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QEvent>
#include <QVersionNumber>

#include "includes/shared_ptr.h"
#include "settings.h"
#include "settingsdialog.h"
#include "spotifysettingspage.h"
#include "ui_spotifysettingspage.h"
#include "core/iconloader.h"
#include "spotify/spotifyservice.h"
#include "widgets/loginstatewidget.h"
#include "constants/spotifysettings.h"

using namespace Qt::Literals::StringLiterals;
using namespace SpotifySettings;

namespace {
constexpr char kGstPluginWikiUrl[] = "https://wiki.strawberrymusicplayer.org/wiki/Installing_GStreamer_Spotify_plugin";
}  // namespace

SpotifySettingsPage::SpotifySettingsPage(SettingsDialog *dialog, const SharedPtr<StreamingServices> streaming_services, QWidget *parent)
    : StreamingSettingsPage(dialog, streaming_services, Song::Source::Spotify, parent),
      ui_(new Ui::SpotifySettingsPage) {

  ui_->setupUi(this);
  setWindowIcon(IconLoader::Load(u"spotify"_s));

  QObject::connect(ui_->checkbox_use_custom_api_credentials, &QCheckBox::toggled, ui_->client_id, &QLineEdit::setEnabled);
  QObject::connect(ui_->checkbox_use_custom_api_credentials, &QCheckBox::toggled, ui_->client_secret, &QLineEdit::setEnabled);
  QObject::connect(ui_->checkbox_use_custom_api_credentials, &QCheckBox::toggled, ui_->label_client_id, &QLabel::setEnabled);
  QObject::connect(ui_->checkbox_use_custom_api_credentials, &QCheckBox::toggled, ui_->label_client_secret, &QLabel::setEnabled);

  QObject::connect(ui_->button_login, &QPushButton::clicked, this, &SpotifySettingsPage::LoginClicked);
  QObject::connect(ui_->login_state, &LoginStateWidget::LogoutClicked, this, &SpotifySettingsPage::LogoutClicked);

  if (dialog) dialog->installEventFilter(this);

  ui_->bitrate->addItem(u"96 kbit/s"_s, static_cast<int>(Bitrate::Bitrate96));
  ui_->bitrate->addItem(u"160 kbit/s"_s, static_cast<int>(Bitrate::Bitrate160));
  ui_->bitrate->addItem(u"320 kbit/s"_s, static_cast<int>(Bitrate::Bitrate320));

  GstRegistry *reg = gst_registry_get();
  if (reg) {
    GstPluginFeature *spotifyaudiosrc = gst_registry_lookup_feature(reg, "spotifyaudiosrc");
    if (spotifyaudiosrc) {
      QString plugin_version;
      GstPlugin *plugin = gst_plugin_feature_get_plugin(spotifyaudiosrc);
      if (plugin) {
        plugin_version = QString::fromUtf8(gst_plugin_get_version(plugin));
        gst_object_unref(plugin);
      }
      gst_object_unref(spotifyaudiosrc);
      // The plugin version is the crate version followed by the commit, for example "0.15.3-RELEASE".
      const QVersionNumber version = QVersionNumber::fromString(plugin_version);
      const QVersionNumber minimum_version(kMinimumGstPluginVersionMajor, kMinimumGstPluginVersionMinor, kMinimumGstPluginVersionMicro);
      if (!version.isNull() && version < minimum_version) {
        const QString wiki_link = QStringLiteral("<a href=\"%1\"><span style=\" text-decoration: underline; color:#2980b9;\">%2</span></a>").arg(QLatin1String(kGstPluginWikiUrl), tr("Wiki").toHtmlEscaped());
        const QString warning_text = tr("The installed GStreamer Spotify plugin version %1 is too old, playing songs from Spotify fails with \"track is not available\". Version %2 or newer is required.").arg(plugin_version, minimum_version.toString()).toHtmlEscaped() + u' ' + tr("See %1 for instructions on how to install the plugin.").toHtmlEscaped().arg(wiki_link);
        ui_->label_warning_text->setText(QStringLiteral("<html><head/><body><p>%1</p></body></html>").arg(warning_text));
        ui_->widget_warning->show();
      }
      else {
        ui_->widget_warning->hide();
      }
    }
    else {
      ui_->widget_warning->show();
    }
  }

  InitStreamingService(QList<QWidget*>() << ui_->button_login << ui_->login_state);

}

SpotifySettingsPage::~SpotifySettingsPage() { delete ui_; }

void SpotifySettingsPage::ConnectService(StreamingService *service) {

  QObject::connect(service, &StreamingService::LoginFailure, this, &SpotifySettingsPage::LoginFailure);
  QObject::connect(service, &StreamingService::LoginSuccess, this, &SpotifySettingsPage::LoginSuccess);

}

void SpotifySettingsPage::ServiceChanged() {

  UpdateLoginState();

}

void SpotifySettingsPage::UpdateLoginState() {

  const SharedPtr<SpotifyService> spotify_service = service<SpotifyService>();
  ui_->login_state->SetLoggedIn(spotify_service && spotify_service->authenticated() ? LoginStateWidget::State::LoggedIn : LoginStateWidget::State::LoggedOut);

}

void SpotifySettingsPage::showEvent(QShowEvent *e) {

  UpdateLoginState();
  SettingsPage::showEvent(e);

}

void SpotifySettingsPage::Load() {

  Settings s;
  s.beginGroup(kSettingsGroup);
  ui_->enable->setChecked(s.value(kEnabled, kDefaultEnabled).toBool());

  if (SpotifyService::HasCompiledCredentials()) {
    ui_->checkbox_use_custom_api_credentials->setVisible(true);
    const bool use_custom_api_credentials = s.value(kUseCustomApiCredentials, false).toBool();
    ui_->checkbox_use_custom_api_credentials->setChecked(use_custom_api_credentials);
    ui_->client_id->setEnabled(use_custom_api_credentials);
    ui_->client_secret->setEnabled(use_custom_api_credentials);
    ui_->label_client_id->setEnabled(use_custom_api_credentials);
    ui_->label_client_secret->setEnabled(use_custom_api_credentials);
  }
  else {
    ui_->checkbox_use_custom_api_credentials->setVisible(false);
    ui_->client_id->setEnabled(true);
    ui_->client_secret->setEnabled(true);
    ui_->label_client_id->setEnabled(true);
    ui_->label_client_secret->setEnabled(true);
  }
  ui_->client_id->setText(s.value(kClientId).toString());
  ui_->client_secret->setText(s.value(kClientSecret).toString());

  ui_->searchdelay->setValue(s.value(kSearchDelay, kDefaultSearchDelay).toInt());
  ui_->artistssearchlimit->setValue(s.value(kArtistsSearchLimit, kDefaultArtistsSearchLimit).toInt());
  ui_->albumssearchlimit->setValue(s.value(kAlbumsSearchLimit, kDefaultAlbumsSearchLimit).toInt());
  ui_->songssearchlimit->setValue(s.value(kSongsSearchLimit, kDefaultSongsSearchLimit).toInt());
  ComboBoxLoadFromSettings(s, ui_->bitrate, QLatin1String(kBitrate), static_cast<int>(kDefaultBitrate));
  ui_->checkbox_fetchalbums->setChecked(s.value(kFetchAlbums, kDefaultFetchAlbums).toBool());
  ui_->checkbox_download_album_covers->setChecked(s.value(kDownloadAlbumCovers, kDefaultDownloadAlbumCovers).toBool());
  ui_->checkbox_remove_remastered->setChecked(s.value(kRemoveRemastered, kDefaultRemoveRemastered).toBool());

  s.endGroup();

  const SharedPtr<SpotifyService> spotify_service = service<SpotifyService>();
  if (spotify_service && spotify_service->authenticated()) ui_->login_state->SetLoggedIn(LoginStateWidget::State::LoggedIn);

  Init(ui_->layout_spotifysettingspage->parentWidget());

  if (!Settings().childGroups().contains(QLatin1String(kSettingsGroup))) set_changed();

}

void SpotifySettingsPage::Save() {

  Settings s;
  s.beginGroup(kSettingsGroup);
  s.setValue(kEnabled, ui_->enable->isChecked());
  SpotifyService::SaveSessionApiCredentialsHash();
  s.setValue(kUseCustomApiCredentials, ui_->checkbox_use_custom_api_credentials->isChecked());
  s.setValue(kClientId, ui_->client_id->text());
  s.setValue(kClientSecret, ui_->client_secret->text());
  s.setValue(kSearchDelay, ui_->searchdelay->value());
  s.setValue(kArtistsSearchLimit, ui_->artistssearchlimit->value());
  s.setValue(kAlbumsSearchLimit, ui_->albumssearchlimit->value());
  s.setValue(kSongsSearchLimit, ui_->songssearchlimit->value());
  s.setValue(kBitrate, ui_->bitrate->currentData().toInt());
  s.setValue(kFetchAlbums, ui_->checkbox_fetchalbums->isChecked());
  s.setValue(kDownloadAlbumCovers, ui_->checkbox_download_album_covers->isChecked());
  s.setValue(kRemoveRemastered, ui_->checkbox_remove_remastered->isChecked());
  s.endGroup();

}

// The session is cleared when the API credentials were changed.
void SpotifySettingsPage::SettingsReloaded() {
  UpdateLoginState();
}

// The API credentials shown are saved and loaded into the service first, so the login uses them instead of the ones which were last saved.
void SpotifySettingsPage::LoginClicked() {

  const SharedPtr<SpotifyService> spotify_service = service<SpotifyService>();
  if (!spotify_service) return;

  Settings s;
  s.beginGroup(kSettingsGroup);
  s.setValue(kUseCustomApiCredentials, ui_->checkbox_use_custom_api_credentials->isChecked());
  s.setValue(kClientId, ui_->client_id->text());
  s.setValue(kClientSecret, ui_->client_secret->text());
  s.endGroup();
  spotify_service->ReloadSettings();
  UpdateLoginState();

  ui_->button_login->setEnabled(false);
  spotify_service->Authenticate();

}

bool SpotifySettingsPage::eventFilter(QObject *object, QEvent *event) {

  if (object == dialog() && event->type() == QEvent::Enter) {
    ui_->button_login->setEnabled(service_running());
  }

  return SettingsPage::eventFilter(object, event);

}

void SpotifySettingsPage::LogoutClicked() {

  if (const SharedPtr<SpotifyService> spotify_service = service<SpotifyService>()) {
    spotify_service->ClearSession();
  }
  ui_->button_login->setEnabled(service_running());
  ui_->login_state->SetLoggedIn(LoginStateWidget::State::LoggedOut);

}

void SpotifySettingsPage::LoginSuccess() {

  if (!isVisible()) return;
  ui_->login_state->SetLoggedIn(LoginStateWidget::State::LoggedIn);
  ui_->button_login->setEnabled(service_running());

}

void SpotifySettingsPage::LoginFailure(const QString &failure_reason) {

  if (!isVisible()) return;
  ShowError(tr("Authentication failed"), failure_reason);
  ui_->button_login->setEnabled(service_running());

}
