/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <gst/gst.h>

#include <QObject>
#include <QIODevice>
#include <QBuffer>
#include <QByteArray>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QList>
#include <QSet>
#include <QHash>
#include <QMultiHash>
#include <QTimer>
#include <QString>
#include <QUrl>
#include <QEventLoop>
#include <QMutex>
#include <QMutexLocker>
#include <QSignalBlocker>

#include "includes/shared_ptr.h"
#include "utilities/urlutils.h"
#include "core/logging.h"
#include "core/signalchecker.h"
#include "core/song.h"
#include "core/database.h"
#include "core/urlhandlers.h"
#include "settings/settings.h"
#include "songloader.h"
#include "tagger/taggerclient.h"
#include "collection/collectionbackend.h"
#include "playlistparsers/cueparser.h"
#include "playlistparsers/parserbase.h"
#include "playlistparsers/playlistparser.h"
#include "constants/backendsettings.h"

#ifdef HAVE_AUDIOCD
#  include "device/cddasongloader.h"
#endif

using namespace Qt::Literals::StringLiterals;

namespace {

constexpr int kDefaultTimeout = 5000;

// Returns the songs in the collection of the file, by the beginning of the loaded track of the file they are loaded in the place of.
// A song is loaded in the place of the loaded track with the same beginning, so the tracks keep the order of the CUE sheet, also when it has tracks of the file after the tracks of another file.
// The other songs are loaded in their order by beginning, before the track with the next beginning, or after the track with the last beginning, so they're kept in order when the CUE sheet has fewer tracks than the collection.
// Without a track with the beginning of a song, like when the file is loaded as one track because the CUE sheet can't be read, all the songs are loaded in the place of the first track.
QHash<qint64, SongList> CollectionSongsByTrack(const SongList &song_group, const Song &first_song, SongList collection_songs) {

  std::stable_sort(collection_songs.begin(), collection_songs.end(), [](const Song &left, const Song &right) { return left.beginning_nanosec() < right.beginning_nanosec(); });

  QList<qint64> track_beginnings;
  for (const Song &collection_song : std::as_const(collection_songs)) {
    if (std::any_of(song_group.constBegin(), song_group.constEnd(), [&first_song, &collection_song](const Song &song) { return song.url() == first_song.url() && song.beginning_nanosec() == collection_song.beginning_nanosec(); })) {
      track_beginnings << collection_song.beginning_nanosec();
    }
  }

  QHash<qint64, SongList> collection_songs_by_track;
  if (track_beginnings.isEmpty()) {
    collection_songs_by_track.insert(first_song.beginning_nanosec(), collection_songs);
    return collection_songs_by_track;
  }

  for (const Song &collection_song : std::as_const(collection_songs)) {
    const QList<qint64>::const_iterator it_track_beginning = std::lower_bound(track_beginnings.constBegin(), track_beginnings.constEnd(), collection_song.beginning_nanosec());
    collection_songs_by_track[it_track_beginning == track_beginnings.constEnd() ? track_beginnings.last() : *it_track_beginning] << collection_song;
  }

  return collection_songs_by_track;

}

}  // namespace

QSet<QString> SongLoader::sRawUriSchemes;

SongLoader::SongLoader(const SharedPtr<UrlHandlers> url_handlers,
                       const SharedPtr<CollectionBackendInterface> collection_backend,
                       const SharedPtr<TaggerClient> tagger_client,
                       QObject *parent)
    : QObject(parent),
      url_handlers_(url_handlers),
      collection_backend_(collection_backend),
      tagger_client_(tagger_client),
      timeout_timer_(new QTimer(this)),
      playlist_parser_(new PlaylistParser(tagger_client, collection_backend, this)),
      cue_parser_(new CueParser(tagger_client, collection_backend, this)),
      parser_(nullptr),
      state_(State::WaitingForType),
      timeout_(kDefaultTimeout),
      typefind_(nullptr),
      buffer_probe_cb_id_(0),
      end_of_stream_(false),
      stopped_(false),
      success_(false) {

  if (sRawUriSchemes.isEmpty()) {
    sRawUriSchemes << u"udp"_s
                   << u"rtsp"_s
                   << u"rtspu"_s
                   << u"rtspt"_s
                   << u"rtsph"_s
                   // The URL schemes of the streaming services, the URL handler is only registered while the service is enabled, so the songs can be added when it's not.
                   << u"subsonic"_s
                   << u"plex"_s
                   << u"tidal"_s
                   << u"spotify"_s
                   << u"qobuz"_s
                   << u"jellyfin"_s;
  }

  timeout_timer_->setSingleShot(true);

  QObject::connect(timeout_timer_, &QTimer::timeout, this, &SongLoader::Timeout);

  // The parsers emit errors from the thread loading the songs, which can be a concurrent thread, use a direct connection so the errors are added before the loading returns, and the caller can read them.
  // The playlist parser forwards the errors of all its parsers, the parser used is connected when it's selected instead, otherwise the errors are added twice.
  QObject::connect(cue_parser_, &CueParser::Error, this, &SongLoader::ParserError, Qt::DirectConnection);

}

SongLoader::~SongLoader() {

  CleanupPipeline();

}

void SongLoader::ParserError(const QString &error) {
  AddError(error);
}

void SongLoader::AddError(const QString &error) {
  QMutexLocker l(&mutex_errors_);
  errors_ << error;
}

QStringList SongLoader::errors() const {
  QMutexLocker l(&mutex_errors_);
  return errors_;
}

// If Success is returned the songs are fully loaded. If BlockingLoadRequired is returned LoadFilenamesBlocking() needs to be called next.
SongLoader::Result SongLoader::Load(const QUrl &url) {

  if (url.isEmpty()) return Result::Error;

  url_ = url;

  if (url_.isLocalFile()) {
    return LoadLocal(url_.toLocalFile());
  }

  if (sRawUriSchemes.contains(url_.scheme()) || url_handlers_->CanHandle(url)) {
    // The URI scheme indicates that it can't possibly be a playlist,
    // or we have a custom handler for the URL, so add it as a raw stream.
    AddAsRawStream();
    return Result::Success;
  }

  preload_func_ = std::bind(&SongLoader::LoadRemote, this);

  return Result::BlockingLoadRequired;

}

// Makes a blocking load in another thread return as soon as possible, the songs are then incomplete and should not be used.
// This doesn't need the event loop of the thread of this object, so it also works when exiting.
void SongLoader::Stop() {

  stopped_ = true;
  playlist_parser_->Stop();
  cue_parser_->Stop();

  // LoadRemote() can be waiting for the typefind, which is otherwise finished in the thread of this object.
  SetStateFinished();
  Q_EMIT LoadRemoteFinished();

}

// Loads the files with only filenames. When finished, songs() contains a complete list of all Song objects, but without metadata.
// This method is blocking, do not call it from the UI thread.
SongLoader::Result SongLoader::LoadFilenamesBlocking() {

  if (stopped_) return Result::Error;

  if (preload_func_) {
    return preload_func_();
  }
  else {
    AddError(tr("Preload function was not set for blocking operation."));
    return Result::Error;
  }

}

bool SongLoader::IsMediaFile(const QString &filename) const {

  // Other files with the name of a CUE sheet, like the CUE sheet itself or lyrics, are not media files.
  const QString suffix = QFileInfo(filename).suffix();
  // The accepted extensions are checked first, so the tagger is only asked for the other files.
  return !Song::kRejectedExtensions.contains(suffix, Qt::CaseInsensitive) && (Song::kAcceptedExtensions.contains(suffix, Qt::CaseInsensitive) || tagger_client_->IsMediaFileBlocking(filename));

}

// Loads the tracks of the CUE sheet of the media file to songs, the relative filenames in the CUE sheet are in the directory of the media file.
// Without the collection lookup, the tracks are not replaced by the tracks in the collection, and the metadata of each media file is only read once.
// Without reporting errors, a CUE sheet which can't be read and missing media files in it are not added to the errors.
SongLoader::Result SongLoader::LoadCueSheet(const QString &media_filename, const QString &cue_filename, SongList &songs, const bool collection_lookup, const bool report_errors) {

  // It's a CUE - create virtual tracks
  QFile cue(cue_filename);
  if (!cue.open(QIODevice::ReadOnly)) {
    if (report_errors) {
      AddError(tr("Could not open CUE file %1 for reading: %2").arg(cue_filename, cue.errorString()));
    }
    return Result::Error;
  }

  SongList cue_songs;
  {
    // The parser reports the errors of the CUE sheet, like a media file in it which doesn't exist.
    const QSignalBlocker blocker(report_errors ? nullptr : cue_parser_);
    cue_songs = cue_parser_->Load(&cue, cue_filename, QFileInfo(media_filename).dir(), collection_lookup).songs;
  }
  cue.close();
  for (const Song &song : cue_songs) {
    if (song.is_valid()) songs << song;
  }

  return Result::Success;

}

SongLoader::Result SongLoader::LoadAudioCD() {

#ifdef HAVE_AUDIOCD
  CDDASongLoader *cdda_song_loader = new CDDASongLoader(QUrl(), this);
  QObject::connect(cdda_song_loader, &CDDASongLoader::LoadError, this, &SongLoader::AudioCDTracksLoadErrorSlot);
  QObject::connect(cdda_song_loader, &CDDASongLoader::SongsLoaded, this, &SongLoader::AudioCDTracksLoadedSlot);
  QObject::connect(cdda_song_loader, &CDDASongLoader::SongsUpdated, this, &SongLoader::AudioCDTracksUpdatedSlot);
  QObject::connect(cdda_song_loader, &CDDASongLoader::LoadingFinished, this, &SongLoader::AudioCDLoadingFinishedSlot);
  cdda_song_loader->LoadSongs();
  return Result::Success;
#else
  AddError(tr("Missing CDDA playback."));
  return Result::Error;
#endif

}

#ifdef HAVE_AUDIOCD

void SongLoader::AudioCDTracksLoadErrorSlot(const QString &error) {

  AddError(error);

}

void SongLoader::AudioCDTracksLoadedSlot(const SongList &songs) {

  songs_ = songs;

  Q_EMIT AudioCDTracksLoaded();

}

void SongLoader::AudioCDTracksUpdatedSlot(const SongList &songs) {

  songs_ = songs;

  Q_EMIT AudioCDTracksUpdated();

}

void SongLoader::AudioCDLoadingFinishedSlot() {

  CDDASongLoader *cdda_song_loader = qobject_cast<CDDASongLoader*>(sender());
  cdda_song_loader->deleteLater();

  Q_EMIT AudioCDLoadingFinished(true);

}

#endif  // HAVE_AUDIOCD

SongLoader::Result SongLoader::LoadLocal(const QString &filename) {

  qLog(Debug) << "Loading local file" << filename;

  // Search in the database.
  const SongList songs = CollectionSongs(filename);
  if (!songs.isEmpty()) {
    songs_ = songs;
    return Result::Success;
  }

  // It's not in the database, load it asynchronously.
  preload_func_ = std::bind(&SongLoader::LoadLocalAsync, this, filename);
  return Result::BlockingLoadRequired;

}

SongList SongLoader::CollectionSongs(const QString &filename) const {

  const SongList songs = collection_backend_->GetSongsByUrl(QUrl::fromLocalFile(filename));
  if (!songs.isEmpty()) {
    return songs;
  }

  const QString canonical_filepath = QFileInfo(filename).canonicalFilePath();
  if (!canonical_filepath.isEmpty() && canonical_filepath != filename) {
    return collection_backend_->GetSongsByUrl(QUrl::fromLocalFile(canonical_filepath));
  }

  return SongList();

}

SongLoader::Result SongLoader::LoadLocalAsync(const QString &filename) {

  QFileInfo fileinfo(filename);

  if (!fileinfo.exists()) {
    AddError(tr("File %1 does not exist.").arg(filename));
    return Result::Error;
  }

  // First check to see if it's a directory - if so we will load all the songs inside right away.
  if (fileinfo.isDir()) {
    LoadLocalDirectory(filename);
    return Result::Success;
  }

  // It's a local file, so check if it looks like a playlist. Read the first few bytes.
  QFile file(filename);
  if (!file.open(QIODevice::ReadOnly)) {
    AddError(tr("Could not open file %1 for reading: %2").arg(filename, file.errorString()));
    return Result::Error;
  }
  QByteArray data(file.read(PlaylistParser::kMagicSize));
  file.close();

  ParserBase *parser = playlist_parser_->ParserForMagic(data);
  if (!parser) {
    // Check the file extension as well, maybe the magic failed, or it was a basic M3U file which is just a plain list of filenames.
    parser = playlist_parser_->ParserForExtension(PlaylistParser::Type::Load, fileinfo.suffix().toLower());
  }

  if (parser) {  // It's a playlist!
    QObject::connect(parser, &ParserBase::Error, this, &SongLoader::ParserError, static_cast<Qt::ConnectionType>(Qt::DirectConnection | Qt::UniqueConnection));
    qLog(Debug) << "Parsing using" << parser->name();
    LoadPlaylist(parser, filename);
    return Result::Success;
  }

  // Check if it's a CUE file
  // The CUE sheet can be of another file, like the CUE sheet of a ripped WAV file next to the file converted to FLAC, then the file itself is loaded, without the errors of the CUE sheet.
  const QString matching_cue = CueParser::FindCueFilename(filename);
  if (QFile::exists(matching_cue)) {
    SongList cue_songs;
    if (LoadCueSheet(filename, matching_cue, cue_songs, false, false) == Result::Success && std::any_of(cue_songs.constBegin(), cue_songs.constEnd(), [&fileinfo](const Song &song) { return QFileInfo(song.url().toLocalFile()) == fileinfo; })) {
      return LoadCueSheet(filename, matching_cue, songs_, true, true);
    }
  }

  // Assume it's just a normal file
  if (IsMediaFile(filename)) {
    Song song(Song::Source::LocalFile);
    song.InitFromFilePartial(filename, fileinfo);
    if (song.is_valid()) {
      songs_ << song;
      return Result::Success;
    }
  }

  return Result::Error;

}

// Completely load songs previously loaded with LoadFilenamesBlocking().
// When finished, the Song objects in songs() contain metadata now. This method is blocking, do not call it from the UI thread.
void SongLoader::LoadMetadataBlocking() {

  for (int i = 0; i < songs_.size() && !stopped_; i++) {
    EffectiveSongLoad(songs_[i]);
  }

}

// Only loads the metadata of the first song.
void SongLoader::LoadFirstMetadataBlocking() {

  if (!songs_.isEmpty() && !stopped_) {
    EffectiveSongLoad(songs_.first());
  }

}

// Completely loads a song which only has the filename, from the collection or the file. This method is blocking, do not call it from the UI thread.
void SongLoader::EffectiveSongLoad(Song &song) {

  if (!song.url().isLocalFile()) return;

  if (song.init_from_file() && song.filetype() != Song::FileType::Unknown) {
    // Maybe we loaded the metadata already, for example from a cuesheet.
    return;
  }

  // First, try to get the song from the collection
  Song collection_song = collection_backend_->GetSongByUrl(song.url());
  if (collection_song.is_valid()) {
    song = collection_song;
  }
  else {
    // It's a normal media file
    const QString filename = song.url().toLocalFile();
    const TaggerResult result = tagger_client_->ReadFileBlocking(filename, song);
    if (!result.success()) {
      qLog(Error) << "Could not read file" << song.url() << result.error_string();
    }
  }

}

void SongLoader::LoadPlaylist(ParserBase *parser, const QString &filename) {

  QFile file(filename);
  if (file.open(QIODevice::ReadOnly)) {
    const ParserBase::LoadResult result = parser->Load(&file, filename, QFileInfo(filename).path());
    songs_ = result.songs;
    playlist_name_ = result.playlist_name;
    file.close();
  }
  else {
    AddError(tr("Could not open playlist file %1 for reading: %2").arg(filename, file.errorString()));
  }

}

void SongLoader::LoadLocalDirectory(const QString &filename) {

  // The media files are found first, so a CUE sheet is loaded for all the files it has tracks of, also files with other names, which can be found before the file with the name of the CUE sheet.
  QStringList media_filenames;
  QSet<QString> media_filename_set;
  QDirIterator it(filename, QDir::Files | QDir::NoDotAndDotDot | QDir::Readable, QDirIterator::Subdirectories);
  while (it.hasNext()) {
    if (stopped_) return;
    const QString media_filename = QDir::cleanPath(it.next());
    if (!IsMediaFile(media_filename)) continue;
    media_filenames << media_filename;
    media_filename_set.insert(media_filename);
  }

  // The files are sorted, so the CUE sheet a file with tracks in more than one CUE sheet is loaded with doesn't depend on the order of the files in the directory.
  media_filenames.sort();

  // The CUE sheet has the filenames as they are written in it, which can be in another case on a case-insensitive filesystem, so the files are matched with the files of the directory, QFileInfo compares them case-insensitively on those filesystems.
  // The files of the directory are found by their case folded canonical path, which is the same for the paths QFileInfo compares as equal, so each file is only compared with the files with that path, and the canonical paths are only made once, when a filename is not found.
  // A file which doesn't exist is not a file of the directory, so it's not compared.
  QHash<QString, QString> directory_filenames;
  QMultiHash<QString, QString> canonical_media_filenames;
  const auto directory_filename = [&media_filenames, &media_filename_set, &directory_filenames, &canonical_media_filenames](const QString &song_filename) {
    if (media_filename_set.contains(song_filename)) return song_filename;
    QHash<QString, QString>::const_iterator it_filename = directory_filenames.constFind(song_filename);
    if (it_filename == directory_filenames.constEnd()) {
      QString media_filename;
      const QFileInfo song_fileinfo(song_filename);
      if (song_fileinfo.exists()) {
        if (canonical_media_filenames.isEmpty()) {
          for (const QString &directory_media_filename : media_filenames) {
            canonical_media_filenames.insert(QFileInfo(directory_media_filename).canonicalFilePath().toCaseFolded(), directory_media_filename);
          }
        }
        const QStringList candidate_filenames = canonical_media_filenames.values(song_fileinfo.canonicalFilePath().toCaseFolded());
        const QStringList::const_iterator it_media_filename = std::find_if(candidate_filenames.constBegin(), candidate_filenames.constEnd(), [&song_fileinfo](const QString &candidate_filename) { return QFileInfo(candidate_filename) == song_fileinfo; });
        if (it_media_filename != candidate_filenames.constEnd()) media_filename = *it_media_filename;
      }
      it_filename = directory_filenames.insert(song_filename, media_filename);
    }
    return it_filename.value();
  };

  // A file with a CUE sheet is loaded as the tracks of the CUE sheet, like a single file, otherwise the whole file is one track.
  // The tracks of a CUE sheet are kept together in the order of the CUE sheet, which can have tracks with different artists.
  // Only the tracks of files in the directory are loaded, and a file with tracks in more than one CUE sheet is loaded with the first one.
  // The whole file is loaded when the CUE sheet can't be read or has no tracks of the file.
  // The CUE sheet is also loaded for a file in the collection, since it can have tracks of other files, which are not in the collection, the files in the collection are replaced by their tracks in the collection below.
  QList<SongList> song_groups;
  QSet<QString> cue_filenames;
  QSet<QString> cue_media_filenames;
  // The CUE sheet of a file is also loaded when the file has tracks in another CUE sheet, since it can have tracks of other files, which have no CUE sheet with their name.
  for (const QString &media_filename : std::as_const(media_filenames)) {
    if (stopped_) return;
    const QString cue_filename = CueParser::FindCueFilename(media_filename);
    if (cue_filename.isEmpty() || cue_filenames.contains(cue_filename)) continue;
    cue_filenames.insert(cue_filename);
    SongList cue_songs;
    // The tracks are loaded without the collection lookup, which reads the metadata of each file once, not for each track.
    // The errors of the CUE sheet are not reported, since the whole file is loaded when the CUE sheet can't be read or has no tracks of the file, like a CUE sheet of a ripped WAV file next to the file converted to FLAC.
    if (LoadCueSheet(media_filename, cue_filename, cue_songs, false, false) != Result::Success) continue;
    SongList song_group;
    QSet<QString> song_group_filenames;
    for (Song song : std::as_const(cue_songs)) {
      const QString song_filename = directory_filename(QDir::cleanPath(song.url().toLocalFile()));
      if (song_filename.isEmpty() || cue_media_filenames.contains(song_filename)) continue;
      song.set_url(QUrl::fromLocalFile(song_filename));
      song_group << song;
      song_group_filenames.insert(song_filename);
    }
    cue_media_filenames.unite(song_group_filenames);
    if (!song_group.isEmpty()) song_groups << song_group;
  }

  for (const QString &media_filename : std::as_const(media_filenames)) {
    if (stopped_) return;
    if (cue_media_filenames.contains(media_filename)) continue;
    Song song(Song::Source::LocalFile);
    song.InitFromFilePartial(media_filename, QFileInfo(media_filename));
    if (song.is_valid()) song_groups << (SongList() << song);
  }

  // The groups are sorted by the filename of their first song, the files without a CUE sheet only have the filename, so the tags of the tracks of a CUE sheet are not used.
  std::stable_sort(song_groups.begin(), song_groups.end(), [](const SongList &left, const SongList &right) { return left.first().url() < right.first().url(); });

  // The files in the collection are loaded as their songs in the collection, so a file with a CUE sheet is loaded as all the tracks of the CUE sheet in the collection, not as the first track only.
  // The collection is looked up once for each file, at its first track, so the file is loaded either as its songs in the collection or as the loaded tracks, also when the file is added to the collection while the directory is loaded.
  // A file only has tracks in one group, the songs of the file in the collection are loaded in the place of its tracks in the group.
  SongList songs;
  QSet<QUrl> collection_urls_looked_up;
  QHash<QUrl, QHash<qint64, SongList>> collection_songs_by_url;
  for (const SongList &song_group : std::as_const(song_groups)) {
    if (stopped_) return;
    for (const Song &song : song_group) {
      if (!collection_urls_looked_up.contains(song.url())) {
        collection_urls_looked_up.insert(song.url());
        const SongList collection_songs = CollectionSongs(song.url().toLocalFile());
        if (!collection_songs.isEmpty()) {
          collection_songs_by_url.insert(song.url(), CollectionSongsByTrack(song_group, song, collection_songs));
        }
      }
      QHash<QUrl, QHash<qint64, SongList>>::iterator it_url = collection_songs_by_url.find(song.url());
      if (it_url == collection_songs_by_url.end()) {
        songs << song;
      }
      else {
        songs << it_url.value().take(song.beginning_nanosec());
      }
    }
  }
  songs_ = songs;

  // Load the first song:
  // all songs will be loaded async, but we want the first one in our list to be fully loaded,
  // so if the user has the "Start playing when adding to playlist" preference behaviour set,
  // it can enjoy the first song being played (seek it, have moodbar, etc.)
  if (!songs_.isEmpty()) EffectiveSongLoad(songs_.first());
}

void SongLoader::AddAsRawStream() {

  Song song(Song::SourceFromURL(url_));
  song.set_valid(true);
  song.set_filetype(Song::FileType::Stream);
  song.set_url(url_);
  song.set_title(url_.toString());
  songs_ << song;

}

void SongLoader::Timeout() {

  // If the typefind already finished, StopTypefind() is queued already.
  if (!SetStateFinished()) return;

  success_ = false;
  AddError(tr("Timed out loading %1.").arg(Utilities::UrlForLog(url_)));
  StopTypefind();

}

QUrl SongLoader::RedirectedUrl() const {

  QUrl url = url_;
  if (GstPad *pad = gst_element_get_static_pad(typefind_, "sink")) {
    GstQuery *query = gst_query_new_uri();
    if (gst_pad_peer_query(pad, query)) {
      gchar *redirected_url = nullptr;
      gst_query_parse_uri_redirection(query, &redirected_url);
      if (redirected_url) {
        url = QUrl::fromEncoded(redirected_url);
        g_free(redirected_url);
      }
    }
    gst_query_unref(query);
    gst_object_unref(pad);
  }

  return url;

}

void SongLoader::StopTypefind() {

  // Relative locations in the playlist are relative to the URL it was downloaded from.
  if (success_ && parser_) {
    parser_->set_base_url(pipeline_ ? RedirectedUrl() : url_);
  }

  // Destroy the pipeline
  if (pipeline_) {
    gst_element_set_state(&*pipeline_, GST_STATE_NULL);
    CleanupPipeline();
  }

  timeout_timer_->stop();

  if (success_ && parser_) {
    qLog(Debug) << "Parsing" << Utilities::UrlForLog(url_) << "with" << parser_->name();

    // Parse the playlist
    QBuffer buf(&buffer_);
    if (buf.open(QIODevice::ReadOnly)) {
      const ParserBase::LoadResult result = parser_->Load(&buf);
      songs_ = result.songs;
      playlist_name_ = result.playlist_name;
      buf.close();
    }

  }
  else if (success_) {
    qLog(Debug) << "Loading" << Utilities::UrlForLog(url_) << "as raw stream";

    // It wasn't a playlist - just put the URL in as a stream
    AddAsRawStream();
  }

  Q_EMIT LoadRemoteFinished();

}

SongLoader::Result SongLoader::LoadRemote() {

  qLog(Debug) << "Loading remote file" << Utilities::UrlForLog(url_);

  // It's not a local file so we have to fetch it to see what it is.
  // We use gstreamer to do this since it handles funky URLs for us (http://, ssh://, etc) and also has typefinder plugins.
  // First we wait for typefinder to tell us what it is.  If it's not text/plain, text/uri-list or application/xml assume it's a song and return success.
  // Otherwise wait to get 512 bytes of data and do magic on it - if the magic fails then we don't know what it is so return failure.
  // If the magic succeeds then we know for sure it's a playlist - so read the rest of the file, parse the playlist and return success.

  // Create the pipeline - it gets unreffed if it goes out of scope
  SharedPtr<GstElement> pipeline(gst_pipeline_new(nullptr), std::bind(&gst_object_unref, std::placeholders::_1));

  // Create the source element automatically based on the URL
  GstElement *source = gst_element_make_from_uri(GST_URI_SRC, url_.toEncoded().constData(), nullptr, nullptr);
  if (!source) {
    AddError(tr("Couldn't create GStreamer source element for %1").arg(Utilities::UrlForLog(url_)));
    return Result::Error;
  }
  gst_bin_add(GST_BIN(&*pipeline), source);

  // The certificate is checked like for playback, when strict SSL is enabled in the backend settings.
  if (g_object_class_find_property(G_OBJECT_GET_CLASS(source), "ssl-strict")) {
    Settings s;
    s.beginGroup(BackendSettings::kSettingsGroup);
    const bool strict_ssl = s.value(BackendSettings::kStrictSSL, BackendSettings::kDefaultStrictSSL).toBool();
    s.endGroup();
    g_object_set(source, "ssl-strict", strict_ssl ? TRUE : FALSE, nullptr);
  }

  // Create the other elements and link them up
  GstElement *typefind = gst_element_factory_make("typefind", nullptr);
  if (!typefind) {
    AddError(tr("Couldn't create GStreamer typefind element for %1").arg(Utilities::UrlForLog(url_)));
    return Result::Error;
  }
  gst_bin_add(GST_BIN(&*pipeline), typefind);

  GstElement *fakesink = gst_element_factory_make("fakesink", nullptr);
  if (!fakesink) {
    AddError(tr("Couldn't create GStreamer fakesink element for %1").arg(Utilities::UrlForLog(url_)));
    return Result::Error;
  }
  gst_bin_add(GST_BIN(&*pipeline), fakesink);

  if (!gst_element_link_many(source, typefind, fakesink, nullptr)) {
    AddError(tr("Couldn't link GStreamer source, typefind and fakesink elements for %1").arg(Utilities::UrlForLog(url_)));
    return Result::Error;
  }

  CHECKED_GCONNECT(typefind, "have-type", &TypeFound, this);
  GstBus *bus = gst_pipeline_get_bus(GST_PIPELINE(&*pipeline));
  if (bus) {
    gst_bus_set_sync_handler(bus, BusCallbackSync, this, nullptr);
    gst_object_unref(bus);
  }

  // Add a probe to the typefind so we can capture the data if it's a playlist.
  // The probe is before the typefind, since the typefind doesn't pass on the data when it can't find the type.
  typefind_ = typefind;
  GstPad *pad = gst_element_get_static_pad(typefind_, "sink");
  if (pad) {
    buffer_probe_cb_id_ = gst_pad_add_probe(pad, static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM), &DataReady, this, nullptr);
    gst_object_unref(pad);
  }

  QEventLoop loop;
  QObject::connect(this, &SongLoader::LoadRemoteFinished, &loop, &QEventLoop::quit);

  // Checked after connecting, when it's stopped after this, the event loop quits as soon as it's started.
  if (stopped_) return Result::Error;

  // The timeout is started when nothing can fail before waiting anymore, and before the pipeline is started, since the pipeline can finish right away, which stops the timeout.
  ScheduleTimeoutAsync();

  pipeline_ = pipeline;
  gst_element_set_state(&*pipeline, GST_STATE_PLAYING);

  // Wait until loading is finished
  loop.exec();

  if (stopped_) {
    // The pipeline is normally stopped in the thread of this object, which might not have an event loop anymore.
    gst_element_set_state(&*pipeline, GST_STATE_NULL);
    return Result::Error;
  }

  // The error is added by what finished the loading.
  return success_ ? Result::Success : Result::Error;

}

void SongLoader::TypeFound(GstElement *typefind, const uint probability, GstCaps *caps, void *self) {

  Q_UNUSED(typefind)
  Q_UNUSED(probability)

  SongLoader *instance = static_cast<SongLoader*>(self);

  if (instance->state_ != State::WaitingForType) return;

  // Check the mimetype
  instance->mime_type_ = QString::fromUtf8(gst_structure_get_name(gst_caps_get_structure(caps, 0)));
  qLog(Debug) << "Mime type is" << instance->mime_type_;
  // Playlists in XML formats, like XSPF, are only found to be XML when they start with an XML declaration, otherwise they are found to be text.
  if (instance->mime_type_ == u"text/plain"_s || instance->mime_type_ == u"text/uri-list"_s || instance->mime_type_ == u"application/xml"_s) {
    // Yeah it might be a playlist, let's get some data and have a better look
    instance->ChangeState(State::WaitingForType, State::WaitingForMagic);
    return;
  }

  // Nope, not a playlist - we're done
  instance->StopTypefindAsync(true);

}

GstPadProbeReturn SongLoader::DataReady(GstPad *pad, GstPadProbeInfo *info, gpointer self) {

  Q_UNUSED(pad)

  SongLoader *instance = reinterpret_cast<SongLoader*>(self);

  if (instance->state_ == State::Finished) {
    return GST_PAD_PROBE_OK;
  }

  if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
    // The typefind doesn't pass on the end of stream when it can't find the type.
    if (GST_EVENT_TYPE(gst_pad_probe_info_get_event(info)) == GST_EVENT_EOS) {
      instance->end_of_stream_ = true;
    }
    return GST_PAD_PROBE_OK;
  }

  GstBuffer *buffer = gst_pad_probe_info_get_buffer(info);
  GstMapInfo map;
  if (gst_buffer_map(buffer, &map, GST_MAP_READ)) {
    // Append the data to the buffer
    instance->buffer_.append(reinterpret_cast<const char*>(map.data), static_cast<qint64>(map.size));
    qLog(Debug) << "Received total" << instance->buffer_.size() << "bytes";
    gst_buffer_unmap(buffer, &map);
  }

  if (instance->state_ == State::WaitingForMagic && (instance->buffer_.size() >= PlaylistParser::kMagicSize || !instance->IsPipelinePlaying())) {
    // Got enough that we can test the magic
    instance->MagicReady();
  }

  return GST_PAD_PROBE_OK;

}

GstBusSyncReply SongLoader::BusCallbackSync(GstBus *bus, GstMessage *msg, gpointer self) {

  Q_UNUSED(bus)

  SongLoader *instance = reinterpret_cast<SongLoader*>(self);

  switch (GST_MESSAGE_TYPE(msg)) {
    case GST_MESSAGE_EOS:
      instance->EndOfStreamReached();
      break;

    case GST_MESSAGE_ERROR:
      instance->ErrorMessageReceived(msg);
      break;

    default:
      break;
  }

  // The messages are handled here only, so they don't need to be queued on the bus.
  // When dropping the message, the sync handler owns it, so it must be unreffed.
  gst_message_unref(msg);
  return GST_BUS_DROP;

}

void SongLoader::ErrorMessageReceived(GstMessage *msg) {

  if (state_ == State::Finished) return;

  GError *error = nullptr;
  gchar *debugs = nullptr;

  gst_message_parse_error(msg, &error, &debugs);

  // The messages can contain the URL, which can have credentials in the query.
  const QString message_str = QString::fromUtf8(error->message);
  qLog(Error) << Utilities::RedactUrls(message_str, url_);
  qLog(Error) << Utilities::RedactUrls(QString::fromUtf8(debugs), url_);

  g_error_free(error);
  g_free(debugs);

  if (message_str == QString::fromUtf8(gst_error_get_message(GST_STREAM_ERROR, GST_STREAM_ERROR_TYPE_NOT_FOUND))) {
    // The typefind gives up before the end of the stream when it can't find the type in the first part of a large stream, and then stops the stream, so the rest of the data can't be received.
    if (!end_of_stream_) {
      StopTypefindAsync(false, tr("Could not load %1, the type is unknown.").arg(Utilities::UrlForLog(url_)));
      return;
    }
    // Don't give up - assume it's a playlist and see if one of our parsers can read it.
    // The whole stream was received before the error, so the data received is all the data.
    if (ChangeState(State::WaitingForType, State::WaitingForMagic)) {
      EndOfStreamReached();
      return;
    }
  }

  StopTypefindAsync(false, tr("Could not load %1: %2").arg(Utilities::UrlForLog(url_), Utilities::RedactUrls(message_str, url_)));

}

void SongLoader::EndOfStreamReached() {

  qLog(Debug) << Q_FUNC_INFO << static_cast<int>(state_.load());

  switch (state_.load()) {
    case State::Finished:
      break;

    case State::WaitingForMagic:
      // Do the magic on the data we have already
      MagicReady();
      if (state_ == State::Finished) break;
      // It looks like a playlist, so parse it

      [[fallthrough]];
    case State::WaitingForData:
      // It's a playlist and we've got all the data - finish and parse it
      StopTypefindAsync(true);
      break;

    case State::WaitingForType:
      StopTypefindAsync(false, tr("Could not load %1, it is empty.").arg(Utilities::UrlForLog(url_)));
      break;
  }

}

void SongLoader::MagicReady() {

  qLog(Debug) << Q_FUNC_INFO;

  parser_ = playlist_parser_->ParserForMagic(buffer_, mime_type_);

  if (!parser_) {
    qLog(Warning) << Utilities::UrlForLog(url_) << "is text, but not a recognised playlist";
    // It doesn't look like a playlist, so just finish
    StopTypefindAsync(false, tr("Could not load %1, it is text, but not a recognised playlist.").arg(Utilities::UrlForLog(url_)));
    return;
  }

  // We'll get more data and parse the whole thing in EndOfStreamReached

  qLog(Debug) << "Magic says" << parser_->name();

  if (parser_) {
    QObject::connect(parser_, &ParserBase::Error, this, &SongLoader::ParserError, static_cast<Qt::ConnectionType>(Qt::DirectConnection | Qt::UniqueConnection));
  }

  if (!ChangeState(State::WaitingForMagic, State::WaitingForData)) return;

  if (!IsPipelinePlaying()) {
    EndOfStreamReached();
  }

}

bool SongLoader::IsPipelinePlaying() {

  GstState state = GST_STATE_NULL;
  GstState pending_state = GST_STATE_NULL;
  // Don't wait for the state change, this is called from the pad probe, while the state change can be waiting for the buffer in the probe.
  GstStateChangeReturn ret = gst_element_get_state(&*pipeline_, &state, &pending_state, 0);

  if (ret == GST_STATE_CHANGE_ASYNC && pending_state == GST_STATE_PLAYING) {
    // We're still on the way to playing
    return true;
  }
  return state == GST_STATE_PLAYING;

}

bool SongLoader::ChangeState(const State from, const State to) {

  State expected = from;
  return state_.compare_exchange_strong(expected, to);

}

bool SongLoader::SetStateFinished() {

  // Only one of the timeout, errors, end of stream and the typefind itself can finish the typefind.
  State expected = state_.load();
  while (expected != State::Finished) {
    if (state_.compare_exchange_weak(expected, State::Finished)) return true;
  }
  return false;

}

void SongLoader::StopTypefindAsync(const bool success, const QString &error) {

  if (!SetStateFinished()) return;

  success_ = success;
  // Only added when this finished the typefind, so an error which lost the race to finish it isn't added.
  if (!error.isEmpty()) {
    AddError(error);
  }

  QMetaObject::invokeMethod(this, &SongLoader::StopTypefind, Qt::QueuedConnection);

}

void SongLoader::ScheduleTimeoutAsync() {

  if (QThread::currentThread() == thread()) {
    ScheduleTimeout();
  }
  else {
    QMetaObject::invokeMethod(this, &SongLoader::ScheduleTimeout, Qt::QueuedConnection);
  }

}

void SongLoader::ScheduleTimeout() {

  timeout_timer_->start(timeout_);

}

void SongLoader::CleanupPipeline() {

  if (pipeline_) {

    gst_element_set_state(&*pipeline_, GST_STATE_NULL);

    if (typefind_ && buffer_probe_cb_id_ != 0) {
      GstPad *pad = gst_element_get_static_pad(typefind_, "sink");
      if (pad) {
        gst_pad_remove_probe(pad, buffer_probe_cb_id_);
        gst_object_unref(pad);
      }
    }

    {
      GstBus *bus = gst_pipeline_get_bus(GST_PIPELINE(&*pipeline_));
      if (bus) {
        gst_bus_set_sync_handler(bus, nullptr, nullptr, nullptr);
        gst_object_unref(bus);
      }
    }

    pipeline_.reset();
    typefind_ = nullptr;
    buffer_probe_cb_id_ = 0;

  }

  state_ = State::Finished;

}
