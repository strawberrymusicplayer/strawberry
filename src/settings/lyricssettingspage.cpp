/*
 * Strawberry Music Player
 * Copyright 2020-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <algorithm>
#include <utility>

#include <QObject>
#include <QList>
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QPalette>
#include <QGroupBox>
#include <QCheckBox>
#include <QComboBox>
#include <QSpinBox>
#include <QLocale>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMessageBox>

#include "settings.h"
#include "settingsdialog.h"
#include "lyricssettingspage.h"
#include "ui_lyricssettingspage.h"
#include "constants/lyricssettings.h"
#include "core/iconloader.h"
#include "lyrics/lyricsproviders.h"
#include "lyrics/lyricsprovider.h"
#include "lyrics/lyricstranslationclient.h"
#include "lyrics/lyricstranslationstorage.h"
#include "widgets/loginstatewidget.h"

using namespace Qt::Literals::StringLiterals;
using namespace LyricsSettings;

LyricsSettingsPage::LyricsSettingsPage(SettingsDialog *dialog, const SharedPtr<LyricsProviders> lyrics_providers, QWidget *parent)
    : SettingsPage(dialog, parent),
      ui_(new Ui::LyricsSettingsPage),
      lyrics_providers_(lyrics_providers),
      provider_selected_(false) {

  ui_->setupUi(this);
  setWindowIcon(IconLoader::Load(u"view-media-lyrics"_s, true, 0, 32));

  QObject::connect(ui_->providers_up, &QPushButton::clicked, this, &LyricsSettingsPage::ProvidersMoveUp);
  QObject::connect(ui_->providers_down, &QPushButton::clicked, this, &LyricsSettingsPage::ProvidersMoveDown);
  QObject::connect(ui_->providers, &QListWidget::currentItemChanged, this, &LyricsSettingsPage::CurrentItemChanged);
  QObject::connect(ui_->providers, &QListWidget::itemSelectionChanged, this, &LyricsSettingsPage::ItemSelectionChanged);
  QObject::connect(ui_->providers, &QListWidget::itemChanged, this, &LyricsSettingsPage::ItemChanged);

  QObject::connect(ui_->button_authenticate, &QPushButton::clicked, this, &LyricsSettingsPage::AuthenticateClicked);
  QObject::connect(ui_->login_state, &LoginStateWidget::LogoutClicked, this, &LyricsSettingsPage::LogoutClicked);

  QObject::connect(ui_->checkbox_custom_api_credentials, &QCheckBox::toggled, ui_->lineedit_api_credential_id, &QLineEdit::setEnabled);
  QObject::connect(ui_->checkbox_custom_api_credentials, &QCheckBox::toggled, ui_->lineedit_api_credential_secret, &QLineEdit::setEnabled);
  QObject::connect(ui_->checkbox_custom_api_credentials, &QCheckBox::toggled, ui_->label_api_credential_id, &QLabel::setEnabled);
  QObject::connect(ui_->checkbox_custom_api_credentials, &QCheckBox::toggled, ui_->label_api_credential_secret, &QLabel::setEnabled);
  QObject::connect(ui_->checkbox_custom_api_credentials, &QCheckBox::toggled, this, &LyricsSettingsPage::CredentialsUiChanged);
  QObject::connect(ui_->lineedit_api_credential_id, &QLineEdit::textEdited, this, &LyricsSettingsPage::CredentialsUiChanged);
  QObject::connect(ui_->lineedit_api_credential_secret, &QLineEdit::textEdited, this, &LyricsSettingsPage::CredentialsUiChanged);

  ui_->login_state->AddCredentialGroup(ui_->widget_authenticate);

  ui_->combobox_translation_service->addItem(tr("Google Translate (no API key needed)"), QLatin1String(kTranslationServiceGoogle));
  ui_->combobox_translation_service->addItem(tr("DeepL (with your own API key)"), QLatin1String(kTranslationServiceDeepL));
  ui_->combobox_translation_display->addItem(tr("Lyrics with the translation below each line"), false);
  ui_->combobox_translation_display->addItem(tr("Only the translation"), true);
  ui_->combobox_translation_storage->addItem(tr("Cache"), QLatin1String(kTranslationStorageCache));
  ui_->combobox_translation_storage->addItem(tr("Tags of the song file"), QLatin1String(kTranslationStorageTags));
  ui_->combobox_translation_storage->addItem(tr("LRC file next to the song"), QLatin1String(kTranslationStorageLrc));
  ui_->combobox_translation_storage->addItem(tr("Do not save"), QLatin1String(kTranslationStorageNone));
  QObject::connect(ui_->combobox_translation_storage, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &LyricsSettingsPage::TranslationUiChanged);
  QObject::connect(ui_->button_translation_clear_cache, &QPushButton::clicked, this, &LyricsSettingsPage::ClearTranslationCache);
  QObject::connect(ui_->translation_ignored_languages, &QListWidget::itemChanged, this, &LyricsSettingsPage::set_changed);
  QObject::connect(ui_->checkbox_translation, &QCheckBox::toggled, this, &LyricsSettingsPage::TranslationUiChanged);
  QObject::connect(ui_->combobox_translation_service, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() {
    UpdateTranslationLanguages(ui_->combobox_translation_language->currentData().toString());
    TranslationUiChanged();
  });

  QObject::connect(ui_->combobox_translation_language, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &LyricsSettingsPage::TranslationUiChanged);

  NoProviderSelected();
  DisableAuthentication();
  ui_->groupbox_api_credentials->setVisible(false);

  if (dialog) dialog->installEventFilter(this);

}

LyricsSettingsPage::~LyricsSettingsPage() { delete ui_; }

void LyricsSettingsPage::Load() {

  credential_drafts_.clear();
  current_credentials_provider_.clear();

  ui_->providers->clear();

  QList<LyricsProvider*> lyrics_providers_sorted = lyrics_providers_->List();
  std::stable_sort(lyrics_providers_sorted.begin(), lyrics_providers_sorted.end(), ProviderCompareOrder);

  for (LyricsProvider *provider : std::as_const(lyrics_providers_sorted)) {
    QListWidgetItem *item = new QListWidgetItem(ui_->providers);
    item->setText(provider->name());
    item->setCheckState(provider->is_enabled() ? Qt::Checked : Qt::Unchecked);
    item->setForeground(provider->is_enabled() ? palette().color(QPalette::Active, QPalette::Text) : palette().color(QPalette::Disabled, QPalette::Text));
  }

  const LyricsTranslationClient::Config translation_config = LyricsTranslationClient::LoadConfig();
  ui_->checkbox_translation->setChecked(translation_config.enabled);
  ui_->combobox_translation_service->setCurrentIndex(ui_->combobox_translation_service->findData(translation_config.service == LyricsTranslationClient::Service::DeepL ? QLatin1String(kTranslationServiceDeepL) : QLatin1String(kTranslationServiceGoogle)));
  UpdateTranslationLanguages(translation_config.language);
  ui_->lineedit_translation_deepl_api_key->setText(translation_config.deepl_api_key);
  ui_->combobox_translation_display->setCurrentIndex(ui_->combobox_translation_display->findData(translation_config.replace));
  LoadIgnoredLanguages(translation_config.ignored_languages);
  QString storage = QLatin1String(kTranslationStorageCache);
  switch (translation_config.storage) {
    case LyricsTranslationStorage::Type::None:
      storage = QLatin1String(kTranslationStorageNone);
      break;
    case LyricsTranslationStorage::Type::Cache:
      break;
    case LyricsTranslationStorage::Type::Tags:
      storage = QLatin1String(kTranslationStorageTags);
      break;
    case LyricsTranslationStorage::Type::Lrc:
      storage = QLatin1String(kTranslationStorageLrc);
      break;
  }
  ui_->combobox_translation_storage->setCurrentIndex(ui_->combobox_translation_storage->findData(storage));
  ui_->spinbox_translation_cache_size->setValue(translation_config.cache_size);
  UpdateTranslationCacheSize();
  TranslationUiChanged();

  Init(ui_->layout_lyricssettingspage->parentWidget());

  if (!Settings().childGroups().contains(QLatin1String(kSettingsGroup))) set_changed();

}

void LyricsSettingsPage::Save() {

  QStringList providers;
  for (int i = 0; i < ui_->providers->count(); ++i) {
    const QListWidgetItem *item = ui_->providers->item(i);
    if (item->checkState() == Qt::Checked) providers << item->text();  // clazy:exclude=reserve-candidates
  }

  Settings s;
  s.beginGroup(kSettingsGroup);
  s.setValue(kProviders, providers);
  s.setValue(kTranslation, ui_->checkbox_translation->isChecked());
  s.setValue(kTranslationService, ui_->combobox_translation_service->currentData().toString());
  s.setValue(kTranslationLanguage, ui_->combobox_translation_language->currentData().toString());
  s.setValue(kTranslationDeepLApiKey, ui_->lineedit_translation_deepl_api_key->text().trimmed());
  s.setValue(kTranslationReplace, ui_->combobox_translation_display->currentData().toBool());
  s.setValue(kTranslationIgnoredLanguages, IgnoredLanguages());
  s.setValue(kTranslationStorage, ui_->combobox_translation_storage->currentData().toString());
  s.setValue(kTranslationCacheSize, ui_->spinbox_translation_cache_size->value());
  s.endGroup();

  for (auto it = credential_drafts_.constBegin(); it != credential_drafts_.constEnd(); ++it) {
    LyricsProvider *provider = lyrics_providers_->ProviderByName(it.key());
    if (!provider) continue;
    SaveCredentialsUi(provider, it.value());
  }

}

void LyricsSettingsPage::UpdateTranslationLanguages(const QString &language) {

  const LyricsTranslationClient::Service service = ui_->combobox_translation_service->currentData().toString() == QLatin1String(kTranslationServiceDeepL) ? LyricsTranslationClient::Service::DeepL : LyricsTranslationClient::Service::Google;

  QList<QPair<QString, QString>> languages;
  const QList<LyricsTranslationClient::Language> &all_languages = LyricsTranslationClient::Languages();
  for (const LyricsTranslationClient::Language &i : all_languages) {
    if (LyricsTranslationClient::LanguageSupported(service, i.code)) languages << qMakePair(LyricsTranslationClient::LanguageName(i.code), i.code);
  }
  std::sort(languages.begin(), languages.end(), [](const QPair<QString, QString> &a, const QPair<QString, QString> &b) { return a.first.localeAwareCompare(b.first) < 0; });

  ui_->combobox_translation_language->clear();
  for (const QPair<QString, QString> &i : std::as_const(languages)) {
    ui_->combobox_translation_language->addItem(i.first, i.second);
  }

  int index = ui_->combobox_translation_language->findData(language);
  if (index == -1) index = ui_->combobox_translation_language->findData(LyricsTranslationClient::DefaultLanguage());
  if (index == -1) index = ui_->combobox_translation_language->findData(u"en-US"_s);
  ui_->combobox_translation_language->setCurrentIndex(index);

}

void LyricsSettingsPage::LoadIgnoredLanguages(const QStringList &ignored_languages) {

  QStringList codes;
  const QList<LyricsTranslationClient::Language> &all_languages = LyricsTranslationClient::Languages();
  for (const LyricsTranslationClient::Language &language : all_languages) {
    const QString code = LyricsTranslationClient::BaseLanguage(language.code);
    if (!codes.contains(code)) codes << code;
  }

  // The ignored languages are listed first, so they are seen without scrolling.
  std::sort(codes.begin(), codes.end(), [&ignored_languages](const QString &a, const QString &b) {
    const bool a_ignored = ignored_languages.contains(a);
    if (a_ignored != ignored_languages.contains(b)) return a_ignored;
    return LyricsTranslationClient::LanguageName(a).localeAwareCompare(LyricsTranslationClient::LanguageName(b)) < 0;
  });

  ui_->translation_ignored_languages->clear();
  for (const QString &code : std::as_const(codes)) {
    QListWidgetItem *item = new QListWidgetItem(LyricsTranslationClient::LanguageName(code));
    item->setData(Qt::UserRole, code);
    item->setCheckState(ignored_languages.contains(code) ? Qt::Checked : Qt::Unchecked);
    ui_->translation_ignored_languages->addItem(item);
  }

}

QStringList LyricsSettingsPage::IgnoredLanguages() const {

  QStringList ignored_languages;
  for (int i = 0; i < ui_->translation_ignored_languages->count(); ++i) {
    const QListWidgetItem *item = ui_->translation_ignored_languages->item(i);
    if (item->checkState() == Qt::Checked) ignored_languages << item->data(Qt::UserRole).toString();  // clazy:exclude=reserve-candidates
  }

  return ignored_languages;

}

void LyricsSettingsPage::UpdateTranslationCacheSize() {

  const qint64 size = LyricsTranslationStorage::CacheSize();
  ui_->button_translation_clear_cache->setText(tr("Clear cache (%1)").arg(QLocale().formattedDataSize(size)));
  ui_->button_translation_clear_cache->setEnabled(size > 0);

}

void LyricsSettingsPage::ClearTranslationCache() {

  LyricsTranslationStorage::ClearCache();
  UpdateTranslationCacheSize();

}

void LyricsSettingsPage::TranslationUiChanged() {

  const bool enabled = ui_->checkbox_translation->isChecked();
  const bool deepl = ui_->combobox_translation_service->currentData().toString() == QLatin1String(kTranslationServiceDeepL);
  ui_->label_translation_service->setEnabled(enabled);
  ui_->combobox_translation_service->setEnabled(enabled);
  ui_->label_translation_language->setEnabled(enabled);
  ui_->combobox_translation_language->setEnabled(enabled);
  ui_->label_translation_deepl_api_key->setEnabled(enabled);
  ui_->lineedit_translation_deepl_api_key->setEnabled(enabled);
  ui_->label_translation_display->setEnabled(enabled);
  ui_->combobox_translation_display->setEnabled(enabled);
  ui_->label_translation_storage->setEnabled(enabled);
  ui_->combobox_translation_storage->setEnabled(enabled);
  ui_->label_translation_storage_info->setEnabled(enabled);
  // The cache can still be cleared when the translation is turned off.
  ui_->label_translation_cache_size->setEnabled(enabled);
  ui_->spinbox_translation_cache_size->setEnabled(enabled);
  const QString storage = ui_->combobox_translation_storage->currentData().toString();
  QString storage_info;
  if (storage == QLatin1String(kTranslationStorageTags)) {
    storage_info = tr("Changes your music files after they stop playing.");
  }
  else if (storage == QLatin1String(kTranslationStorageLrc)) {
    storage_info = tr("Creates a file like \"Song.%1.lrc\" for each translated song.").arg(ui_->combobox_translation_language->currentData().toString());
  }
  ui_->label_translation_storage_info->setText(storage_info);
  ui_->label_translation_storage_info->setVisible(!storage_info.isEmpty());
  ui_->label_translation_ignored_languages->setEnabled(enabled);
  ui_->translation_ignored_languages->setEnabled(enabled);
  ui_->label_translation_deepl_api_key->setVisible(deepl);
  ui_->lineedit_translation_deepl_api_key->setVisible(deepl);

}

void LyricsSettingsPage::CurrentItemChanged(QListWidgetItem *item_current, QListWidgetItem *item_previous) {

  Q_UNUSED(item_previous)

  if (item_current) {
    const int row = ui_->providers->row(item_current);
    ui_->providers_up->setEnabled(row != 0);
    ui_->providers_down->setEnabled(row != ui_->providers->count() - 1);
    LyricsProvider *provider = lyrics_providers_->ProviderByName(item_current->text());
    if (provider) {
      if (provider->authentication_required()) {
        ui_->login_state->SetLoggedIn(provider->authenticated() ? LoginStateWidget::State::LoggedIn : LoginStateWidget::State::LoggedOut);
        ui_->button_authenticate->setEnabled(true);
        ui_->button_authenticate->show();
        ui_->login_state->show();
        ui_->label_auth_info->setText(QStringLiteral("%1 needs authentication.").arg(provider->name()));
      }
      else {
        DisableAuthentication();
        ui_->label_auth_info->setText(QStringLiteral("%1 does not need authentication.").arg(provider->name()));
      }
      UpdateCredentialsUi(provider);
      provider_selected_ = true;
    }
  }
  else {
    DisableAuthentication();
    UpdateCredentialsUi(nullptr);
    NoProviderSelected();
    ui_->providers_up->setEnabled(false);
    ui_->providers_down->setEnabled(false);
    provider_selected_ = false;
  }

}

void LyricsSettingsPage::ItemSelectionChanged() {

  if (ui_->providers->selectedItems().count() == 0) {
    DisableAuthentication();
    UpdateCredentialsUi(nullptr);
    NoProviderSelected();
    ui_->providers_up->setEnabled(false);
    ui_->providers_down->setEnabled(false);
    provider_selected_ = false;
  }
  else {
    if (ui_->providers->currentItem() && !provider_selected_) {
      CurrentItemChanged(ui_->providers->currentItem(), nullptr);
    }
  }

}

void LyricsSettingsPage::ProvidersMoveUp() { ProvidersMove(-1); }

void LyricsSettingsPage::ProvidersMoveDown() { ProvidersMove(+1); }

void LyricsSettingsPage::ProvidersMove(const int d) {

  const int row = ui_->providers->currentRow();
  QListWidgetItem *item = ui_->providers->takeItem(row);
  ui_->providers->insertItem(row + d, item);
  ui_->providers->setCurrentRow(row + d);

  set_changed();

}

void LyricsSettingsPage::ItemChanged(QListWidgetItem *item) {

  item->setForeground((item->checkState() == Qt::Checked) ? palette().color(QPalette::Active, QPalette::Text) : palette().color(QPalette::Disabled, QPalette::Text));

  set_changed();

}

void LyricsSettingsPage::NoProviderSelected() {
  ui_->label_auth_info->setText(tr("No provider selected."));
}

void LyricsSettingsPage::DisableAuthentication() {

  ui_->login_state->SetLoggedIn(LoginStateWidget::State::LoggedOut);
  ui_->button_authenticate->setEnabled(false);
  ui_->login_state->hide();
  ui_->button_authenticate->hide();

}

void LyricsSettingsPage::DisconnectAuthentication(LyricsProvider *provider) const {

  QObject::disconnect(provider, &LyricsProvider::AuthenticationFailure, this, &LyricsSettingsPage::AuthenticationFailure);
  QObject::disconnect(provider, &LyricsProvider::AuthenticationSuccess, this, &LyricsSettingsPage::AuthenticationSuccess);

}

void LyricsSettingsPage::UpdateCredentialsUi(LyricsProvider *provider) {

  // Cleared up-front so CredentialsUiChanged() ignores the programmatic setChecked()/setText() calls below, which fire the very signals it listens to.
  current_credentials_provider_.clear();

  if (!provider || !provider->supports_custom_api_credentials()) {
    ui_->groupbox_api_credentials->setVisible(false);
    return;
  }

  ui_->groupbox_api_credentials->setVisible(true);

  ui_->label_api_credential_id->setText(provider->api_credentials_id_label());
  ui_->label_api_credential_secret->setText(provider->api_credentials_secret_label());
  ui_->label_api_credential_secret->setVisible(provider->api_credentials_use_secret());
  ui_->lineedit_api_credential_secret->setVisible(provider->api_credentials_use_secret());

  // A credentials_draft captured earlier this session takes precedence over what's currently saved, so switching providers back and forth doesn't lose in-progress edits before Save()/Cancel().
  CredentialsDraft credentials_draft;
  const bool has_credentials_draft = credential_drafts_.contains(provider->name());
  if (has_credentials_draft) {
    credentials_draft = credential_drafts_.value(provider->name());
  }
  else {
    Settings s;
    s.beginGroup(provider->api_credentials_settings_group());
    credentials_draft.use_custom_api_credentials = s.value(provider->api_credentials_use_custom_key(), false).toBool();
    credentials_draft.id = s.value(provider->api_credentials_id_key()).toString();
    credentials_draft.secret = s.value(provider->api_credentials_secret_key()).toString();
    s.endGroup();
  }

  if (!provider->has_compiled_api_credentials()) {
    ui_->checkbox_custom_api_credentials->hide();
    ui_->lineedit_api_credential_id->setEnabled(true);
    ui_->lineedit_api_credential_secret->setEnabled(true);
    ui_->label_api_credential_id->setEnabled(true);
    ui_->label_api_credential_secret->setEnabled(true);
  }
  else {
    ui_->checkbox_custom_api_credentials->show();
    ui_->checkbox_custom_api_credentials->setChecked(credentials_draft.use_custom_api_credentials);
    ui_->lineedit_api_credential_id->setEnabled(credentials_draft.use_custom_api_credentials);
    ui_->lineedit_api_credential_secret->setEnabled(credentials_draft.use_custom_api_credentials);
    ui_->label_api_credential_id->setEnabled(credentials_draft.use_custom_api_credentials);
    ui_->label_api_credential_secret->setEnabled(credentials_draft.use_custom_api_credentials);
  }

  ui_->lineedit_api_credential_id->setText(credentials_draft.id);
  ui_->lineedit_api_credential_secret->setText(credentials_draft.secret);

  // Seed the credentials_draft map with this provider's current (possibly just-loaded) values so Save() has something to persist for it even if the user never touches its fields this session.
  if (!has_credentials_draft) {
    credential_drafts_.insert(provider->name(), credentials_draft);
  }

  current_credentials_provider_ = provider->name();

}

void LyricsSettingsPage::SaveCredentialsUi(LyricsProvider *provider, const CredentialsDraft &credentials_draft) {

  if (!provider || !provider->supports_custom_api_credentials()) return;

  Settings s;
  s.beginGroup(provider->api_credentials_settings_group());
  s.setValue(provider->api_credentials_use_custom_key(), credentials_draft.use_custom_api_credentials);
  s.setValue(provider->api_credentials_id_key(), credentials_draft.id);
  s.setValue(provider->api_credentials_secret_key(), credentials_draft.secret);
  s.endGroup();

}

// The credentials are not in the fields yet when Init() stores the values to compare with, so changing them back to those values, for example by clearing them, must also be saved.
void LyricsSettingsPage::CredentialsUiChanged() {

  if (current_credentials_provider_.isEmpty()) return;

  CredentialsDraft credentials_draft;
  credentials_draft.use_custom_api_credentials = ui_->checkbox_custom_api_credentials->isChecked();
  credentials_draft.id = ui_->lineedit_api_credential_id->text();
  credentials_draft.secret = ui_->lineedit_api_credential_secret->text();

  credential_drafts_.insert(current_credentials_provider_, credentials_draft);

  set_changed();

}

// The login can end after selecting another provider, so the signals are connected until it does, and only disconnected here in case the previous login never ended.
void LyricsSettingsPage::AuthenticateClicked() {

  if (!ui_->providers->currentItem()) return;
  LyricsProvider *provider = lyrics_providers_->ProviderByName(ui_->providers->currentItem()->text());
  if (!provider) return;

  // Persist the currently-edited custom credential selection first and reload it into the provider, so Authenticate() below uses whatever is currently shown in the UI rather than whatever was last saved.
  CredentialsDraft credentials_draft;
  credentials_draft.use_custom_api_credentials = ui_->checkbox_custom_api_credentials->isChecked();
  credentials_draft.id = ui_->lineedit_api_credential_id->text();
  credentials_draft.secret = ui_->lineedit_api_credential_secret->text();
  SaveCredentialsUi(provider, credentials_draft);
  provider->ReloadSettings();

  ui_->button_authenticate->setEnabled(false);
  ui_->login_state->SetLoggedIn(LoginStateWidget::State::LoginInProgress);
  DisconnectAuthentication(provider);
  QObject::connect(provider, &LyricsProvider::AuthenticationFailure, this, &LyricsSettingsPage::AuthenticationFailure);
  QObject::connect(provider, &LyricsProvider::AuthenticationSuccess, this, &LyricsSettingsPage::AuthenticationSuccess);
  provider->Authenticate();

}

void LyricsSettingsPage::LogoutClicked() {

  if (!ui_->providers->currentItem()) return;
  LyricsProvider *provider = lyrics_providers_->ProviderByName(ui_->providers->currentItem()->text());
  if (!provider) return;
  provider->ClearSession();

  ui_->button_authenticate->setEnabled(true);
  ui_->login_state->SetLoggedIn(LoginStateWidget::State::LoggedOut);

}

void LyricsSettingsPage::AuthenticationSuccess() {

  LyricsProvider *provider = qobject_cast<LyricsProvider*>(sender());
  if (!provider) return;
  DisconnectAuthentication(provider);

  if (!ui_->providers->currentItem() || ui_->providers->currentItem()->text() != provider->name()) return;

  ui_->login_state->SetLoggedIn(LoginStateWidget::State::LoggedIn);
  ui_->button_authenticate->setEnabled(true);

}

void LyricsSettingsPage::AuthenticationFailure(const QString &error) {

  LyricsProvider *provider = qobject_cast<LyricsProvider*>(sender());
  if (!provider) return;
  DisconnectAuthentication(provider);

  if (!ui_->providers->currentItem() || ui_->providers->currentItem()->text() != provider->name()) return;

  if (isVisible()) QMessageBox::warning(this, tr("Authentication failed"), error);

  ui_->login_state->SetLoggedIn(LoginStateWidget::State::LoggedOut);
  ui_->button_authenticate->setEnabled(true);

}

bool LyricsSettingsPage::ProviderCompareOrder(LyricsProvider *a, LyricsProvider *b) {
  return a->order() < b->order();
}
