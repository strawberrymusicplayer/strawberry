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

#include <algorithm>
#include <optional>

#include <QtGlobal>
#include <QByteArray>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QUrlQuery>
#include <QLocale>
#include <QMetaObject>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>

#include "includes/shared_ptr.h"
#include "constants/lyricssettings.h"
#include "core/logging.h"
#include "network/networkaccessmanager.h"
#include "settings/settings.h"
#include "lyricstranslationclient.h"

using namespace Qt::Literals::StringLiterals;

namespace {

constexpr char kGoogleUrl[] = "https://translate.googleapis.com/translate_a/t";
constexpr char kDeepLFreeUrl[] = "https://api-free.deepl.com/v2/translate";
constexpr char kDeepLProUrl[] = "https://api.deepl.com/v2/translate";

// DeepL accepts at most 50 texts in a request.
constexpr qsizetype kMaxTextsPerRequest = 50;
constexpr qsizetype kMaxCharactersPerRequest = 4500;
constexpr int kMaxCachedTranslations = 100;

}  // namespace

LyricsTranslationClient::LyricsTranslationClient(const SharedPtr<NetworkAccessManager> network, const SharedPtr<TaggerClient> tagger_client, QObject *parent)
    : HttpBaseRequest(network, parent),
      config_(LoadConfig()),
      id_(0),
      active_(false),
      storage_(new LyricsTranslationStorage(tagger_client, this)),
      translations_cache_(kMaxCachedTranslations) {

  UpdateStorage();

}

const QList<LyricsTranslationClient::Language> &LyricsTranslationClient::Languages() {

  static const QList<Language> languages = {
    {u"ar"_s, u"ar"_s, u"AR"_s},
    {u"az"_s, u"az"_s, QString()},
    {u"be"_s, u"be"_s, QString()},
    {u"bg"_s, u"bg"_s, u"BG"_s},
    {u"bn"_s, u"bn"_s, QString()},
    {u"ca"_s, u"ca"_s, QString()},
    {u"cs"_s, u"cs"_s, u"CS"_s},
    {u"da"_s, u"da"_s, u"DA"_s},
    {u"de"_s, u"de"_s, u"DE"_s},
    {u"el"_s, u"el"_s, u"EL"_s},
    {u"en-GB"_s, u"en"_s, u"EN-GB"_s},
    {u"en-US"_s, u"en"_s, u"EN-US"_s},
    {u"es"_s, u"es"_s, u"ES"_s},
    {u"et"_s, u"et"_s, u"ET"_s},
    {u"fa"_s, u"fa"_s, QString()},
    {u"fi"_s, u"fi"_s, u"FI"_s},
    {u"fr"_s, u"fr"_s, u"FR"_s},
    {u"he"_s, u"iw"_s, u"HE"_s},
    {u"hi"_s, u"hi"_s, QString()},
    {u"hr"_s, u"hr"_s, QString()},
    {u"hu"_s, u"hu"_s, u"HU"_s},
    {u"hy"_s, u"hy"_s, QString()},
    {u"id"_s, u"id"_s, u"ID"_s},
    {u"it"_s, u"it"_s, u"IT"_s},
    {u"ja"_s, u"ja"_s, u"JA"_s},
    {u"ka"_s, u"ka"_s, QString()},
    {u"kk"_s, u"kk"_s, QString()},
    {u"ko"_s, u"ko"_s, u"KO"_s},
    {u"lt"_s, u"lt"_s, u"LT"_s},
    {u"lv"_s, u"lv"_s, u"LV"_s},
    {u"ms"_s, u"ms"_s, QString()},
    {u"nb"_s, u"no"_s, u"NB"_s},
    {u"nl"_s, u"nl"_s, u"NL"_s},
    {u"pl"_s, u"pl"_s, u"PL"_s},
    {u"pt-BR"_s, u"pt"_s, u"PT-BR"_s},
    {u"pt-PT"_s, u"pt-PT"_s, u"PT-PT"_s},
    {u"ro"_s, u"ro"_s, u"RO"_s},
    {u"ru"_s, u"ru"_s, u"RU"_s},
    {u"sk"_s, u"sk"_s, u"SK"_s},
    {u"sl"_s, u"sl"_s, u"SL"_s},
    {u"sr"_s, u"sr"_s, QString()},
    {u"sv"_s, u"sv"_s, u"SV"_s},
    {u"th"_s, u"th"_s, u"TH"_s},
    {u"tr"_s, u"tr"_s, u"TR"_s},
    {u"uk"_s, u"uk"_s, u"UK"_s},
    {u"uz"_s, u"uz"_s, QString()},
    {u"vi"_s, u"vi"_s, u"VI"_s},
    {u"zh-CN"_s, u"zh-CN"_s, u"ZH-HANS"_s},
    {u"zh-TW"_s, u"zh-TW"_s, u"ZH-HANT"_s},
  };

  return languages;

}

LyricsTranslationClient::Language LyricsTranslationClient::FindLanguage(const QString &code) {

  const QList<Language> &languages = Languages();
  const auto it = std::find_if(languages.cbegin(), languages.cend(), [&code](const Language &language) { return language.code == code; });

  return it == languages.cend() ? Language() : *it;

}

bool LyricsTranslationClient::LanguageSupported(const Service service, const QString &code) {

  const Language language = FindLanguage(code);

  return service == Service::DeepL ? !language.deepl_code.isEmpty() : !language.google_code.isEmpty();

}

QString LyricsTranslationClient::LanguageName(const QString &code) {

  // QLocale returns the name of the default variant for these, like American English.
  static const QHash<QString, QString> names = {
    {u"en"_s, u"English"_s},
    {u"es"_s, u"Español"_s},
    {u"pt"_s, u"Português"_s},
    {u"zh"_s, u"中文"_s},
  };
  if (names.contains(code)) return names.value(code);

  const QLocale locale(code);
  QString name = locale.nativeLanguageName();
  if (name.isEmpty()) name = QLocale::languageToString(locale.language());
  if (!name.isEmpty()) name[0] = name.at(0).toUpper();
  // The names of the other variants, like British English, already tell them apart.
  if (code == "pt-BR"_L1) name += " ("_L1 + locale.nativeTerritoryName() + u')';

  return name;

}

QString LyricsTranslationClient::BaseLanguage(const QString &code) {

  // The codes which Google uses for Hebrew, Norwegian, Indonesian and Javanese.
  static const QHash<QString, QString> aliases = {
    {u"iw"_s, u"he"_s},
    {u"no"_s, u"nb"_s},
    {u"in"_s, u"id"_s},
    {u"jw"_s, u"jv"_s},
  };
  const QString base_code = code.section(u'-', 0, 0).toLower();

  return aliases.value(base_code, base_code);

}

QString LyricsTranslationClient::DefaultLanguage() {

  const QString system_code = QLocale::system().bcp47Name();
  const QString system_name = QLocale::system().name().replace(u'_', u'-');
  const QString system_language = system_code.section(u'-', 0, 0);
  for (const QString &code : {system_name, system_code, system_language}) {
    if (!FindLanguage(code).code.isEmpty()) return code;
  }
  // The system can use a variant which is not in the list, for example Portuguese in Angola.
  const QList<Language> &languages = Languages();
  if (system_language != "en"_L1) {
    for (const Language &language : languages) {
      if (language.code.section(u'-', 0, 0) == system_language) return language.code;
    }
  }

  return u"en-US"_s;

}

LyricsTranslationClient::Config LyricsTranslationClient::LoadConfig() {

  Config config;
  Settings s;
  s.beginGroup(LyricsSettings::kSettingsGroup);
  config.enabled = s.value(LyricsSettings::kTranslation, LyricsSettings::kDefaultTranslation).toBool();
  config.service = s.value(LyricsSettings::kTranslationService).toString() == QLatin1String(LyricsSettings::kTranslationServiceDeepL) ? Service::DeepL : Service::Google;
  config.language = s.value(LyricsSettings::kTranslationLanguage).toString();
  config.deepl_api_key = s.value(LyricsSettings::kTranslationDeepLApiKey).toString().trimmed();
  config.replace = s.value(LyricsSettings::kTranslationReplace, LyricsSettings::kDefaultTranslationReplace).toBool();
  config.ignored_languages = s.value(LyricsSettings::kTranslationIgnoredLanguages).toStringList();
  config.ignored_languages.sort();
  const QString storage = s.value(LyricsSettings::kTranslationStorage).toString();
  if (storage == QLatin1String(LyricsSettings::kTranslationStorageNone)) config.storage = LyricsTranslationStorage::Type::None;
  else if (storage == QLatin1String(LyricsSettings::kTranslationStorageTags)) config.storage = LyricsTranslationStorage::Type::Tags;
  else if (storage == QLatin1String(LyricsSettings::kTranslationStorageLrc)) config.storage = LyricsTranslationStorage::Type::Lrc;
  else config.storage = LyricsTranslationStorage::Type::Cache;
  config.cache_size = std::max(s.value(LyricsSettings::kTranslationCacheSize, LyricsSettings::kDefaultTranslationCacheSize).toInt(), 1);
  s.endGroup();
  if (!LanguageSupported(config.service, config.language)) {
    config.language = DefaultLanguage();
    if (!LanguageSupported(config.service, config.language)) config.language = u"en-US"_s;
  }

  return config;

}

bool LyricsTranslationClient::ReloadSettings() {

  const Config config = LoadConfig();
  if (config == config_) return false;

  Cancel();
  config_ = config;
  translations_cache_.clear();
  UpdateStorage();

  return true;

}

void LyricsTranslationClient::UpdateStorage() {

  // Without the translation nothing is saved, so tags which are not written yet are dropped.
  storage_->SetType(config_.enabled ? config_.storage : LyricsTranslationStorage::Type::None, static_cast<qint64>(config_.cache_size) * 1024 * 1024);

}

QString LyricsTranslationClient::service_name() const {
  return config_.service == Service::DeepL ? u"DeepL"_s : u"Google Translate"_s;
}

QByteArray LyricsTranslationClient::authorization_header() const {
  return "DeepL-Auth-Key " + config_.deepl_api_key.toUtf8();
}

bool LyricsTranslationClient::IsTranslatable(const QString &line) {
  return std::any_of(line.cbegin(), line.cend(), [](const QChar c) { return c.isLetter() || c.isSurrogate(); });
}

QUrl LyricsTranslationClient::DeepLUrl(const QString &api_key) {

  // The API keys of the free plan end with :fx and only work with their own host.
  return QUrl(QLatin1String(api_key.endsWith(":fx"_L1) ? kDeepLFreeUrl : kDeepLProUrl));

}

QString LyricsTranslationClient::ServiceId() const {
  return config_.service == Service::DeepL ? QLatin1String(LyricsSettings::kTranslationServiceDeepL) : QLatin1String(LyricsSettings::kTranslationServiceGoogle);
}

bool LyricsTranslationClient::IsIgnored(const LyricsTranslationStorage::Translation &translation) const {
  return config_.ignored_languages.contains(translation.source_language);
}

QStringList LyricsTranslationClient::TranslatedLines(const LyricsTranslationStorage::Translation &translation) const {
  return IsIgnored(translation) ? QStringList(translation.lines.size(), QString()) : translation.lines;
}

quint64 LyricsTranslationClient::Translate(const LyricsTranslationStorage::Lyrics &lyrics) {

  Cancel();

  ++id_;
  active_ = true;
  lyrics_ = lyrics;

  for (const QString &line : lyrics.lines) {
    const QString text = line.trimmed();
    if (IsTranslatable(text) && !texts_.contains(text)) texts_ << text;
  }

  if (texts_.isEmpty()) {
    EmitFinishedLater(QStringList(lyrics.lines.size(), QString()), QString());
    return id_;
  }

  storage_->Load(lyrics_, ServiceId(), config_.language, [this, id = id_](const std::optional<LyricsTranslationStorage::Translation> &saved_translation, const bool saved) {
    if (!active_ || id != id_) return;
    std::optional<LyricsTranslationStorage::Translation> translation = saved_translation;
    if (!translation) {
      // Another song can have the same lyrics, then the translation is reused, but it still needs to be saved for this song.
      if (const LyricsTranslationStorage::Translation *cached_translation = translations_cache_.object(lyrics_.Hash())) translation = *cached_translation;
    }
    if (!translation) {
      StartRequests();
      return;
    }
    // The translation is moved to where it should be when the setting was changed, so the song is not translated again.
    if (!saved_translation || (!saved && !IsIgnored(*translation))) storage_->Save(lyrics_, *translation, IsIgnored(*translation));
    translations_cache_.insert(lyrics_.Hash(), new LyricsTranslationStorage::Translation(*translation));
    EmitFinishedLater(TranslatedLines(*translation), QString());
  });

  return id_;

}

void LyricsTranslationClient::StartRequests() {

  if (config_.service == Service::DeepL && config_.deepl_api_key.isEmpty()) {
    EmitFinishedLater(QStringList(), tr("The DeepL API key is missing"));
    return;
  }

  SendNextRequest();

}

void LyricsTranslationClient::Cancel() {

  AbortNetworkReplies();
  active_ = false;
  lyrics_ = LyricsTranslationStorage::Lyrics();
  texts_.clear();
  translations_.clear();

}

void LyricsTranslationClient::EmitFinishedLater(const QStringList &translated_lines, const QString &error) {

  // Queued, so the caller always has the ID before the result.
  QMetaObject::invokeMethod(this, [this, id = id_, translated_lines, error]() {
    if (!active_ || id != id_) return;
    active_ = false;
    Q_EMIT TranslationFinished(id, translated_lines, error);
  }, Qt::QueuedConnection);

}

void LyricsTranslationClient::SendNextRequest() {

  QStringList texts;
  qsizetype characters = 0;
  for (qsizetype i = translations_.size(); i < texts_.size() && texts.size() < kMaxTextsPerRequest; ++i) {
    characters += texts_.at(i).size();
    if (!texts.isEmpty() && characters > kMaxCharactersPerRequest) break;
    texts << texts_.at(i);
  }

  const Language language = FindLanguage(config_.language);
  QNetworkReply *reply = nullptr;
  if (config_.service == Service::DeepL) {
    QJsonObject json_object;
    json_object["text"_L1] = QJsonArray::fromStringList(texts);
    json_object["target_lang"_L1] = language.deepl_code;
    reply = CreatePostRequest(DeepLUrl(config_.deepl_api_key), json_object);
  }
  else {
    QUrl url(QString::fromLatin1(kGoogleUrl));
    QUrlQuery url_query;
    url_query.addQueryItem(u"client"_s, u"gtx"_s);
    url_query.addQueryItem(u"sl"_s, u"auto"_s);
    url_query.addQueryItem(u"tl"_s, language.google_code);
    url.setQuery(url_query);
    ParamList params;
    params.reserve(texts.size());
    for (const QString &text : std::as_const(texts)) {
      params << Param(u"q"_s, text);
    }
    reply = CreatePostRequest(url, params);
  }

  const qsizetype count = texts.size();
  QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, count]() { HandleReply(reply, count); });

}

void LyricsTranslationClient::HandleReply(QNetworkReply *reply, const qsizetype count) {

  if (!replies_.contains(reply)) return;
  replies_.removeAll(reply);
  QObject::disconnect(reply, nullptr, this, nullptr);
  reply->deleteLater();

  const QByteArray data = reply->readAll();
  if (reply->error() != QNetworkReply::NoError || reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) {
    Finish(ErrorText(reply, data));
    return;
  }

  const std::optional<Translations> translations = config_.service == Service::DeepL ? ParseDeepLReply(data, count, FindLanguage(config_.language).deepl_code) : ParseGoogleReply(data, count);
  if (!translations) {
    Finish(tr("Received an invalid reply"));
    return;
  }

  translations_ << *translations;
  if (translations_.size() < texts_.size()) {
    SendNextRequest();
  }
  else {
    Finish();
  }

}

QString LyricsTranslationClient::ErrorText(QNetworkReply *reply, const QByteArray &data) const {

  const int http_status_code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
  switch (http_status_code) {
    case 0:
      return reply->errorString();
    case 403:
      if (config_.service == Service::DeepL) return tr("The DeepL API key is invalid");
      break;
    case 429:
      return tr("Too many requests, try again later");
    case 456:
      if (config_.service == Service::DeepL) return tr("The DeepL character limit has been reached");
      break;
    default:
      break;
  }

  const QString message = QJsonDocument::fromJson(data).object()["message"_L1].toString();
  if (!message.isEmpty()) return message;

  return tr("Received HTTP code %1").arg(http_status_code);

}

void LyricsTranslationClient::Finish(const QString &error) {

  const quint64 id = id_;
  QStringList translated_lines;

  if (error.isEmpty()) {
    QHash<QString, QString> translations;
    for (qsizetype i = 0; i < texts_.size(); ++i) {
      translations.insert(texts_.at(i), translations_.at(i).text.simplified());
    }
    LyricsTranslationStorage::Translation translation;
    translation.service = ServiceId();
    translation.language = config_.language;
    // The language is decided for all the lyrics, the detected language of a single short line is often wrong.
    translation.source_language = MainLanguage(lyrics_.lines, texts_, translations_);
    translation.lines.reserve(lyrics_.lines.size());
    for (const QString &line : std::as_const(lyrics_.lines)) {
      const QString text = line.trimmed();
      const QString translated_text = translations.value(text);
      // Lines which are already in the language are not repeated.
      translation.lines << (translated_text.compare(text.simplified(), Qt::CaseInsensitive) == 0 ? QString() : translated_text);
    }
    translated_lines = TranslatedLines(translation);
    storage_->Save(lyrics_, translation, IsIgnored(translation));
    translations_cache_.insert(lyrics_.Hash(), new LyricsTranslationStorage::Translation(translation));
  }
  else {
    Error(error);
  }

  Cancel();

  Q_EMIT TranslationFinished(id, translated_lines, error);

}

QString LyricsTranslationClient::MainLanguage(const QStringList &lines, const QStringList &texts, const Translations &translations) {

  QHash<QString, QString> languages;
  for (qsizetype i = 0; i < std::min(texts.size(), translations.size()); ++i) {
    languages.insert(texts.at(i), translations.at(i).source_language);
  }

  // Repeated lines, like a chorus, count each time.
  QHash<QString, qsizetype> characters;
  QString main_language;
  for (const QString &line : lines) {
    const QString text = line.trimmed();
    const QString source_language = languages.value(text);
    if (source_language.isEmpty()) continue;
    characters[source_language] += text.size();
    if (main_language.isEmpty() || characters.value(source_language) > characters.value(main_language)) main_language = source_language;
  }

  return main_language;

}

std::optional<LyricsTranslationClient::Translations> LyricsTranslationClient::ParseGoogleReply(const QByteArray &data, const qsizetype count) {

  // An array with an array for each text, which has the translation and the detected language.
  const QJsonArray json_array = QJsonDocument::fromJson(data).array();
  if (json_array.size() != count) return std::nullopt;

  Translations translations;
  translations.reserve(count);
  for (const QJsonValue &json_value : json_array) {
    const QJsonArray json_translation = json_value.toArray();
    const QJsonValue json_text = json_translation.at(0);
    if (!json_text.isString()) return std::nullopt;
    translations << Translation{json_text.toString(), BaseLanguage(json_translation.at(1).toString())};
  }

  return translations;

}

std::optional<LyricsTranslationClient::Translations> LyricsTranslationClient::ParseDeepLReply(const QByteArray &data, const qsizetype count, const QString &deepl_code) {

  const QJsonArray json_translations = QJsonDocument::fromJson(data).object()["translations"_L1].toArray();
  if (json_translations.size() != count) return std::nullopt;

  Translations translations;
  translations.reserve(count);
  for (const QJsonValue &json_value : json_translations) {
    const QJsonObject json_translation = json_value.toObject();
    if (!json_translation["text"_L1].isString()) return std::nullopt;
    // DeepL can rephrase a text which already is in the language, that is not a translation.
    const QString source_language = BaseLanguage(json_translation["detected_source_language"_L1].toString());
    translations << Translation{source_language == BaseLanguage(deepl_code) ? QString() : json_translation["text"_L1].toString(), source_language};
  }

  return translations;

}
