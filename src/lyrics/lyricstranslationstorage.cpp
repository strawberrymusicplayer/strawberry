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
#include <functional>
#include <optional>

#include <QtGlobal>
#include <QtConcurrentRun>
#include <QByteArray>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHash>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/standardpaths.h"
#include "constants/lyricssettings.h"
#include "tagger/taggerclient.h"
#include "tagger/taggerreply.h"
#include "tagger/taggerresult.h"
#include "lyricstranslationstorage.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

// The header is always these lines in this order.
constexpr char kHeaderProgram[] = "[re:Strawberry translation]";
constexpr char kHeaderLanguage[] = "la";
constexpr char kHeaderService[] = "translationservice";
constexpr char kHeaderSource[] = "translationsource";
constexpr char kHeaderSourceLanguage[] = "translationsourcelanguage";
constexpr qsizetype kHeaderLines = 5;

constexpr qint64 kMaxFileSize = 1024 * 1024;
constexpr int kPendingTagsIntervalMs = 1000;

QString HeaderLine(const char *key, const QString &value) {
  return u'[' + QLatin1String(key) + u':' + value + u']';
}

QString Timestamp(const uint time) {
  return u"[%1:%2.%3]"_s.arg(time / 60000, 2, 10, u'0').arg(time / 1000 % 60, 2, 10, u'0').arg(time / 10 % 100, 2, 10, u'0');
}

}  // namespace

LyricsTranslationStorage::LyricsTranslationStorage(const SharedPtr<TaggerClient> tagger_client, QObject *parent)
    : QObject(parent),
      tagger_client_(tagger_client),
      write_state_(make_shared<WriteState>()),
      type_(Type::Cache),
      max_cache_size_(static_cast<qint64>(LyricsSettings::kDefaultTranslationCacheSize) * 1024 * 1024),
      timer_pending_tags_(new QTimer(this)) {

  timer_pending_tags_->setSingleShot(true);
  timer_pending_tags_->setInterval(kPendingTagsIntervalMs);
  QObject::connect(timer_pending_tags_, &QTimer::timeout, this, &LyricsTranslationStorage::SavePendingTags);

}

QString LyricsTranslationStorage::Lyrics::Hash() const {

  QCryptographicHash hash(QCryptographicHash::Sha1);
  for (const QString &line : lines) {
    hash.addData(line.toUtf8());
    hash.addData(QByteArrayLiteral("\n"));
  }
  for (const uint time : times) {
    hash.addData(QByteArray::number(time));
    hash.addData(QByteArrayLiteral(","));
  }

  return QString::fromLatin1(hash.result().toHex());

}

bool LyricsTranslationStorage::Translation::IsEmpty() const {
  return std::all_of(lines.cbegin(), lines.cend(), [](const QString &line) { return line.isEmpty(); });
}

QString LyricsTranslationStorage::ToText(const Lyrics &lyrics, const Translation &translation) {

  QStringList text_lines;
  text_lines.reserve(kHeaderLines + lyrics.lines.size());
  text_lines << QLatin1String(kHeaderProgram)
             << HeaderLine(kHeaderLanguage, translation.language)
             << HeaderLine(kHeaderService, translation.service)
             << HeaderLine(kHeaderSource, lyrics.Hash())
             << HeaderLine(kHeaderSourceLanguage, translation.source_language);
  for (qsizetype i = 0; i < lyrics.lines.size(); ++i) {
    // The lyrics are used for lines without a translation, so the text is complete for other players.
    const QString line = translation.lines.value(i).isEmpty() ? lyrics.lines.at(i).simplified() : translation.lines.at(i);
    text_lines << (i < lyrics.times.size() ? Timestamp(lyrics.times.at(i)) + line : line);
  }

  return text_lines.join(u'\n') + u'\n';

}

bool LyricsTranslationStorage::IsOurText(const QString &text) {
  return text.startsWith(QLatin1String(kHeaderProgram));
}

std::optional<LyricsTranslationStorage::Translation> LyricsTranslationStorage::FromText(const QString &text, const Lyrics &lyrics, const QString &service, const QString &language) {

  if (!IsOurText(text)) return std::nullopt;

  QString normalized_text = text;
  normalized_text.replace("\r\n"_L1, "\n"_L1);
  QStringList text_lines = normalized_text.split(u'\n');
  if (text_lines.size() < kHeaderLines || text_lines.at(1) != HeaderLine(kHeaderLanguage, language) || text_lines.at(2) != HeaderLine(kHeaderService, service) || text_lines.at(3) != HeaderLine(kHeaderSource, lyrics.Hash())) {
    return std::nullopt;
  }

  Translation translation;
  translation.service = service;
  translation.language = language;
  translation.source_language = text_lines.at(4).section(u':', 1).chopped(1);

  text_lines = text_lines.mid(kHeaderLines);
  // Empty lines at the end can be removed by the tags, everything else needs to match the lyrics.
  while (text_lines.size() > lyrics.lines.size() && text_lines.last().isEmpty()) text_lines.removeLast();
  while (text_lines.size() < lyrics.lines.size() && lyrics.lines.at(text_lines.size()).trimmed().isEmpty()) text_lines << QString();
  if (text_lines.size() != lyrics.lines.size()) return std::nullopt;

  static const QRegularExpression regex_timestamp(u"^\\[\\d+:\\d{2}\\.\\d{2}\\]"_s);
  translation.lines.reserve(text_lines.size());
  for (qsizetype i = 0; i < text_lines.size(); ++i) {
    QString line = text_lines.at(i);
    if (!lyrics.times.isEmpty()) line.remove(regex_timestamp);
    line = line.simplified();
    translation.lines << (line.compare(lyrics.lines.at(i).simplified(), Qt::CaseInsensitive) == 0 ? QString() : line);
  }

  return translation;

}

QString LyricsTranslationStorage::LrcFilename(const QString &filename, const QString &language) {

  // The collection only reads LRC files with the same name as the song file, so with the language the translation is not used as the lyrics.
  const QFileInfo fileinfo(filename);
  return fileinfo.path() + u'/' + fileinfo.completeBaseName() + u'.' + language + u".lrc"_s;

}

QString LyricsTranslationStorage::CacheDirectory() {
  return StandardPaths::WritableLocation(StandardPaths::StandardLocation::CacheLocation) + u"/translations"_s;
}

QString LyricsTranslationStorage::CacheFilename(const Lyrics &lyrics, const QString &service, const QString &language) {
  return CacheDirectory() + u'/' + lyrics.Hash() + u'-' + service + u'-' + language + u".lrc"_s;
}

qint64 LyricsTranslationStorage::CacheSize() {

  qint64 size = 0;
  const QFileInfoList files = QDir(CacheDirectory()).entryInfoList(QStringList() << u"*.lrc"_s, QDir::Files);
  for (const QFileInfo &fileinfo : files) size += fileinfo.size();

  return size;

}

void LyricsTranslationStorage::ClearCache() {

  const QFileInfoList files = QDir(CacheDirectory()).entryInfoList(QStringList() << u"*.lrc"_s, QDir::Files);
  for (const QFileInfo &fileinfo : files) {
    if (!QFile::remove(fileinfo.filePath())) qLog(Error) << "Could not remove" << fileinfo.filePath();
  }

}

void LyricsTranslationStorage::LimitCache() {

  // Oldest first.
  const QFileInfoList files = QDir(CacheDirectory()).entryInfoList(QStringList() << u"*.lrc"_s, QDir::Files, QDir::Time | QDir::Reversed);
  qint64 size = 0;
  for (const QFileInfo &fileinfo : files) size += fileinfo.size();
  for (const QFileInfo &fileinfo : files) {
    if (size <= max_cache_size_) break;
    if (QFile::remove(fileinfo.filePath())) size -= fileinfo.size();
  }

}

void LyricsTranslationStorage::SetType(const Type type, const qint64 max_cache_size) {

  type_ = type;
  max_cache_size_ = max_cache_size;
  // Tags which are not written yet are not wanted anymore, they are still in the cache.
  if (type_ != Type::Tags) pending_tags_.clear();
  QMutexLocker l(&write_state_->mutex);
  write_state_->save_tags = type_ == Type::Tags;

}

QString LyricsTranslationStorage::ReadTextFile(const QString &filename) {

  QFile file(filename);
  if (!file.exists() || file.size() > kMaxFileSize) return QString();
  if (!file.open(QIODevice::ReadOnly)) {
    qLog(Error) << "Could not open" << filename << "for reading:" << file.errorString();
    return QString();
  }

  return QString::fromUtf8(file.readAll());

}

bool LyricsTranslationStorage::WriteTextFile(const QString &filename, const QString &text) {

  QSaveFile file(filename);
  const QByteArray data = text.toUtf8();
  if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
    qLog(Error) << "Could not write" << filename << ":" << file.errorString();
    return false;
  }

  return true;

}

std::optional<LyricsTranslationStorage::Translation> LyricsTranslationStorage::LoadFromCache(const Lyrics &lyrics, const QString &service, const QString &language) {
  return FromText(ReadTextFile(CacheFilename(lyrics, service, language)), lyrics, service, language);
}

void LyricsTranslationStorage::SaveToCache(const Lyrics &lyrics, const Translation &translation) {

  if (!QDir().mkpath(CacheDirectory())) {
    qLog(Error) << "Could not create directory" << CacheDirectory();
    return;
  }
  if (WriteTextFile(CacheFilename(lyrics, translation.service, translation.language), ToText(lyrics, translation))) LimitCache();

}

void LyricsTranslationStorage::Load(const Lyrics &lyrics, const QString &service, const QString &language, const LoadCallback &callback) {

  if (type_ == Type::None) {
    callback(std::nullopt, true);
    return;
  }

  const bool saved = type_ == Type::Cache || lyrics.filename.isEmpty();
  const auto load_from_cache = [lyrics, service, language, callback, saved]() {
    callback(LoadFromCache(lyrics, service, language), saved);
  };

  if (type_ == Type::Lrc && !lyrics.filename.isEmpty()) {
    const std::optional<Translation> translation = FromText(ReadTextFile(LrcFilename(lyrics.filename, language)), lyrics, service, language);
    if (translation) {
      callback(translation, true);
      return;
    }
  }
  else if (type_ == Type::Tags && !lyrics.filename.isEmpty() && tagger_client_) {
    // Reading the tags can take long, for example from a network share.
    QFutureWatcher<QString> *watcher = new QFutureWatcher<QString>(this);
    QObject::connect(watcher, &QFutureWatcher<QString>::finished, this, [watcher, lyrics, service, language, callback, load_from_cache]() {
      watcher->deleteLater();
      const std::optional<Translation> translation = FromText(watcher->result(), lyrics, service, language);
      if (translation) {
        callback(translation, true);
      }
      else {
        load_from_cache();
      }
    });
    watcher->setFuture(QtConcurrent::run([tagger_client = tagger_client_, filename = lyrics.filename]() {
      QString text;
      (void)tagger_client->LoadSongLyricsTranslationBlocking(filename, text);
      return text;
    }));
    return;
  }

  load_from_cache();

}

bool LyricsTranslationStorage::SaveToLrc(const Lyrics &lyrics, const Translation &translation) {

  const QString lrc_filename = LrcFilename(lyrics.filename, translation.language);
  // Never replace a file from somewhere else.
  if (QFile::exists(lrc_filename) && !IsOurText(ReadTextFile(lrc_filename))) {
    qLog(Warning) << "Not replacing" << lrc_filename << "which is not from Strawberry";
    return false;
  }

  return WriteTextFile(lrc_filename, ToText(lyrics, translation));

}

void LyricsTranslationStorage::Save(const Lyrics &lyrics, const Translation &translation, const bool cache_only) {

  if (type_ == Type::None) return;

  // Without any translated line there is nothing to save to the song, the cache still remembers that it does not need to be translated.
  const bool save_to_song = !cache_only && !lyrics.filename.isEmpty() && !translation.IsEmpty();
  if (type_ == Type::Lrc && save_to_song && SaveToLrc(lyrics, translation)) return;

  // The tags are written later, so the translation is always in the cache too, in case writing them fails or Strawberry exits before.
  SaveToCache(lyrics, translation);

  if (type_ == Type::Tags && save_to_song && tagger_client_) {
    pending_tags_.insert(lyrics.filename, ToText(lyrics, translation));
    SavePendingTags();
  }

}

void LyricsTranslationStorage::SetPlayingFile(const QString &filename) {

  if (filename == playing_filename_) return;

  playing_filename_ = filename;
  if (!filename.isEmpty()) {
    QMutexLocker l(&write_state_->mutex);
    write_state_->used_filenames.insert(filename);
  }
  SavePendingTags();

}

void LyricsTranslationStorage::SavePendingTags() {

  {
    QMutexLocker l(&write_state_->mutex);
    write_state_->used_filenames.removeIf([this](const QString &filename) { return filename != playing_filename_ && !(file_in_use_ && file_in_use_(filename)); });
  }

  for (QHash<QString, QString>::iterator it = pending_tags_.begin(); it != pending_tags_.end();) {
    if (it.key() == playing_filename_) {
      ++it;
      continue;
    }
    if (file_in_use_ && file_in_use_(it.key())) {
      timer_pending_tags_->start();
      ++it;
      continue;
    }
    // The file can be played again, or the setting changed, while the request is waiting for other files.
    const auto can_save = [write_state = write_state_, filename = it.key()]() {
      QMutexLocker l(&write_state->mutex);
      return write_state->save_tags && !write_state->used_filenames.contains(filename);
    };
    const TaggerReplyPtr reply = tagger_client_->SaveSongLyricsTranslationAsync(it.key(), it.value(), can_save);
    QObject::connect(&*reply, &TaggerReply::Finished, this, [this, text = it.value()](const QString &filename, const TaggerResult &result) {
      if (result.error_code == TaggerResult::ErrorCode::Canceled) {
        if (type_ != Type::Tags || pending_tags_.contains(filename)) return;
        pending_tags_.insert(filename, text);
        SavePendingTags();
        return;
      }
      if (!result.success()) qLog(Error) << "Could not save lyrics translation to" << filename << ":" << result.error_string();
    });
    it = pending_tags_.erase(it);
  }

}
