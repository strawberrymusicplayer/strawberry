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

#ifndef LYRICSTRANSLATIONCLIENT_H
#define LYRICSTRANSLATIONCLIENT_H

#include "config.h"

#include <optional>

#include <QtGlobal>
#include <QObject>
#include <QCache>
#include <QList>
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QUrl>

#include "includes/shared_ptr.h"
#include "network/httpbaserequest.h"
#include "lyricstranslationstorage.h"

class QNetworkReply;
class NetworkAccessManager;
class TaggerClient;

// Translates lyrics line by line with Google Translate, which doesn't need an API key, or with DeepL using the API key of the user.
class LyricsTranslationClient : public HttpBaseRequest {
  Q_OBJECT

 public:
  explicit LyricsTranslationClient(const SharedPtr<NetworkAccessManager> network, const SharedPtr<TaggerClient> tagger_client = SharedPtr<TaggerClient>(), QObject *parent = nullptr);

  enum class Service {
    Google,
    DeepL
  };

  struct Config {
    bool enabled = false;
    Service service = Service::Google;
    QString language;
    QString deepl_api_key;
    // Whether the translation is shown in place of the lyrics, instead of below each line.
    bool replace = false;
    // Sorted base codes, lyrics in these languages are not translated.
    QStringList ignored_languages;
    LyricsTranslationStorage::Type storage = LyricsTranslationStorage::Type::Cache;
    // In MiB.
    int cache_size = 0;
    bool operator==(const Config &other) const = default;
  };

  struct Language {
    // The language as used by QLocale, this is the code which is saved in the settings.
    QString code;
    QString google_code;
    // Empty when the language is not supported by DeepL.
    QString deepl_code;
  };

  static const QList<Language> &Languages();
  static bool LanguageSupported(const Service service, const QString &code);
  static QString LanguageName(const QString &code);
  // Returns the code without the variant, and the same code for a language when the services use different codes for it.
  static QString BaseLanguage(const QString &code);
  // The language of the system if it's supported, otherwise English.
  static QString DefaultLanguage();
  static Config LoadConfig();

  const Config &config() const { return config_; }
  // Returns true if the settings which affect the translation were changed.
  bool ReloadSettings();

  // Starts translating the lines and replaces the translation in progress, only one is active at a time.
  // The result has the same number of lines, a line is empty when there is no translation to show for it.
  quint64 Translate(const LyricsTranslationStorage::Lyrics &lyrics);
  // See LyricsTranslationStorage::SetPlayingFile().
  void SetPlayingFile(const QString &filename) { storage_->SetPlayingFile(filename); }
  // See LyricsTranslationStorage::SetFileInUseCallback().
  void SetFileInUseCallback(const LyricsTranslationStorage::FileInUseCallback &file_in_use) { storage_->SetFileInUseCallback(file_in_use); }
  void Cancel();

  // Whether the line has anything to translate, lines can be empty or only have symbols, like a note.
  static bool IsTranslatable(const QString &line);
  static QUrl DeepLUrl(const QString &api_key);
  struct Translation {
    QString text;
    // The base code of the language which the service detected, empty if unknown.
    QString source_language;
  };
  using Translations = QList<Translation>;
  // Returns the language of most of the lines, the texts are the different lines which were translated.
  static QString MainLanguage(const QStringList &lines, const QStringList &texts, const Translations &translations);
  // Returns the translations of a reply, or std::nullopt if the reply is invalid or does not have the expected number of translations.
  static std::optional<Translations> ParseGoogleReply(const QByteArray &data, const qsizetype count);
  static std::optional<Translations> ParseDeepLReply(const QByteArray &data, const qsizetype count, const QString &deepl_code);

 Q_SIGNALS:
  void TranslationFinished(const quint64 id, const QStringList &translated_lines, const QString &error);

 protected:
  QString service_name() const override;
  bool authentication_required() const override { return config_.service == Service::DeepL; }
  bool authenticated() const override { return config_.service == Service::DeepL && !config_.deepl_api_key.isEmpty(); }
  bool use_authorization_header() const override { return config_.service == Service::DeepL; }
  QByteArray authorization_header() const override;

 private:
  static Language FindLanguage(const QString &code);
  QString ErrorText(QNetworkReply *reply, const QByteArray &data) const;
  // The service as saved in the settings and with the translations.
  QString ServiceId() const;
  bool IsIgnored(const LyricsTranslationStorage::Translation &translation) const;
  void UpdateStorage();
  void StartRequests();
  void SendNextRequest();
  void HandleReply(QNetworkReply *reply, const qsizetype count);
  void Finish(const QString &error = QString());
  void EmitFinishedLater(const QStringList &translated_lines, const QString &error);
  // Returns the lines to show.
  QStringList TranslatedLines(const LyricsTranslationStorage::Translation &translation) const;

 private:
  Config config_;
  quint64 id_;
  bool active_;
  LyricsTranslationStorage *storage_;
  LyricsTranslationStorage::Lyrics lyrics_;
  // The lines to translate without duplicates, a chorus is only translated once.
  QStringList texts_;
  Translations translations_;
  // The translations by the hash of the lyrics, only for the current settings.
  QCache<QString, LyricsTranslationStorage::Translation> translations_cache_;
};

#endif  // LYRICSTRANSLATIONCLIENT_H
