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

#ifndef LYRICSTRANSLATIONSTORAGE_H
#define LYRICSTRANSLATIONSTORAGE_H

#include "config.h"

#include <functional>
#include <optional>

#include <QtGlobal>
#include <QObject>
#include <QHash>
#include <QList>
#include <QMutex>
#include <QSet>
#include <QString>
#include <QStringList>

#include "includes/shared_ptr.h"

class QTimer;
class TaggerClient;

// Saves the translations of lyrics in the cache, in the tags of the song files or in LRC files next to the song files.
// The cache is also used when a translation can't be saved to the song or next to it, for example for streams.
class LyricsTranslationStorage : public QObject {
  Q_OBJECT

 public:
  explicit LyricsTranslationStorage(const SharedPtr<TaggerClient> tagger_client, QObject *parent = nullptr);

  enum class Type {
    None,
    Cache,
    Tags,
    Lrc
  };

  // The lyrics to translate.
  struct Lyrics {
    QStringList lines;
    // The time of each line in milliseconds, empty when the lyrics are not synchronized.
    QList<uint> times;
    // The song file, empty when the translation can't be saved to the song or next to it.
    QString filename;
    QString Hash() const;
    bool operator==(const Lyrics &other) const = default;
  };

  struct Translation {
    QString service;
    QString language;
    // The base code of the language of the lyrics, empty if unknown.
    QString source_language;
    // The same number of lines as the lyrics, a line without a translation is empty.
    QStringList lines;
    bool IsEmpty() const;
  };

  // The translation as text in the LRC format, with a header which tells which lyrics it is for.
  static QString ToText(const Lyrics &lyrics, const Translation &translation);
  // Returns std::nullopt if the text is not a translation for these lyrics from this service to this language.
  static std::optional<Translation> FromText(const QString &text, const Lyrics &lyrics, const QString &service, const QString &language);
  static QString LrcFilename(const QString &filename, const QString &language);

  static QString CacheDirectory();
  static qint64 CacheSize();
  static void ClearCache();

  // The cache size is in bytes.
  void SetType(const Type type, const qint64 max_cache_size);

  // saved is false when the translation is only in the cache, but should be saved to the song or next to it.
  using LoadCallback = std::function<void(const std::optional<Translation> &translation, const bool saved)>;
  // The callback is called directly, or later from the event loop when the tags of the file are read.
  void Load(const Lyrics &lyrics, const QString &service, const QString &language, const LoadCallback &callback);
  // With cache_only, the song files are not changed.
  void Save(const Lyrics &lyrics, const Translation &translation, const bool cache_only);

  // The tags of a file are not written while it's playing, they are written when another file is playing or playback is stopped.
  void SetPlayingFile(const QString &filename);
  // Returns whether the file is still used for playback after another file started playing, for example while it's fading out.
  using FileInUseCallback = std::function<bool(const QString &filename)>;
  void SetFileInUseCallback(const FileInUseCallback &file_in_use) { file_in_use_ = file_in_use; }

 private:
  static bool IsOurText(const QString &text);
  static QString CacheFilename(const Lyrics &lyrics, const QString &service, const QString &language);
  static QString ReadTextFile(const QString &filename);
  static bool WriteTextFile(const QString &filename, const QString &text);
  static std::optional<Translation> LoadFromCache(const Lyrics &lyrics, const QString &service, const QString &language);
  void SaveToCache(const Lyrics &lyrics, const Translation &translation);
  void LimitCache();
  bool SaveToLrc(const Lyrics &lyrics, const Translation &translation);
  void SavePendingTags();

 private:
  // Used by the tagger thread to check whether a file can still be written when it's the turn of its request.
  struct WriteState {
    QMutex mutex;
    // The playing file, and the files played before which can still be fading out.
    QSet<QString> used_filenames;
    bool save_tags = false;
  };

  const SharedPtr<TaggerClient> tagger_client_;
  const SharedPtr<WriteState> write_state_;
  Type type_;
  qint64 max_cache_size_;
  QString playing_filename_;
  // The translations to write to the tags by filename.
  QHash<QString, QString> pending_tags_;
  FileInUseCallback file_in_use_;
  // Tries again to write the tags of files which were still in use.
  QTimer *timer_pending_tags_;
};

#endif  // LYRICSTRANSLATIONSTORAGE_H
