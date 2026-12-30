/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2019-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef PARSERBASE_H
#define PARSERBASE_H

#include "config.h"

#include <atomic>

#include <QtGlobal>
#include <QObject>
#include <QDir>
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QUrl>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "constants/playlistsettings.h"

class QIODevice;
class CollectionBackendInterface;
class TaggerClient;

class ParserBase : public QObject {
  Q_OBJECT

 public:
  explicit ParserBase(const SharedPtr<TaggerClient> tagger_client, const SharedPtr<CollectionBackendInterface> collection_backend, QObject *parent = nullptr);

  class LoadResult {
   public:
    LoadResult(const SongList &_songs = SongList(), const QString &_playlist_name = QString()) : songs(_songs), playlist_name(_playlist_name) {}
    SongList songs;
    QString playlist_name;
  };

  virtual QString name() const = 0;
  virtual QStringList file_extensions() const = 0;
  virtual bool load_supported() const = 0;
  virtual bool save_supported() const = 0;
  virtual QString mime_type() const { return QString(); }

  virtual bool TryMagic(const QByteArray &data) const = 0;

  virtual LoadResult Load(QIODevice *device, const QString &playlist_path = QLatin1String(""), const QDir &dir = QDir(), const bool collection_lookup = true) const = 0;
  virtual void Save(const QString &playlist_name, const SongList &songs, QIODevice *device, const QDir &dir = QDir(), const PlaylistSettings::PathType path_type = PlaylistSettings::PathType::Automatic) const = 0;

  void set_base_url(const QUrl &base_url) { base_url_ = base_url; }

  void Stop() { stopped_ = true; }

 Q_SIGNALS:
  void Error(const QString &error) const;

 protected:
  Song LoadSong(const QString &filename_or_url, const qint64 beginning, const int track, const QDir &dir, const bool collection_lookup) const;
  Song LoadSongOrMissingFile(const QString &location, const int track, const QDir &dir, const bool collection_lookup) const;
  void LoadSong(const QString &location, const qint64 beginning, const int track, const QDir &dir, Song &song, const bool collection_lookup) const;

  QString ResolveLocation(const QString &location) const;
  static bool HasUrlScheme(const QString &location);
  static bool IsUrl(const QString &location, const QDir &dir);
  static QString AbsoluteFilename(const QString &filename, const QDir &dir);

  static int CueTrack(const Song &song) { return song.has_cue() && song.track() > 0 ? song.track() : 0; }

  static QString URLOrFilename(const QUrl &url, const QDir &dir, const PlaylistSettings::PathType path_type);

  static bool HasLineBreak(const QString &text);
  static QString WithoutLineBreaks(const QString &text);

 private:
  static QString LocalFilename(const QString &filename_or_url, const QDir &dir);

  const SharedPtr<TaggerClient> tagger_client_;
  const SharedPtr<CollectionBackendInterface> collection_backend_;
  QUrl base_url_;
  std::atomic<bool> stopped_;
};

#endif  // PARSERBASE_H
