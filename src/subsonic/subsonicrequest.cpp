/*
 * Strawberry Music Player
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

#include "config.h"

#include <cmath>

#include <QObject>
#include <QDir>
#include <QMimeDatabase>
#include <QByteArray>
#include <QByteArrayList>
#include <QString>
#include <QUrl>
#include <QUrlQuery>
#include <QDateTime>
#include <QImage>
#include <QImageReader>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QSslConfiguration>
#include <QSslSocket>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonValue>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/song.h"
#include "network/networkaccessmanager.h"
#include "network/networktimeouts.h"
#include "utilities/strutils.h"
#include "utilities/urlutils.h"
#include "utilities/imageutils.h"
#include "utilities/mimeutils.h"
#include "utilities/coverutils.h"
#include "constants/timeconstants.h"
#include "subsonicservice.h"
#include "subsonicurlhandler.h"
#include "subsonicbaserequest.h"
#include "subsonicrequest.h"

using namespace Qt::Literals::StringLiterals;

namespace {
constexpr int kMaxConcurrentAlbumsRequests = 3;
constexpr int kMaxConcurrentAlbumSongsRequests = 3;
constexpr int kMaxConcurrentAlbumCoverRequests = 1;
}  // namespace

SubsonicRequest::SubsonicRequest(SubsonicService *service, SubsonicUrlHandler *url_handler, const SharedPtr<NetworkAccessManager> network, QObject *parent)
    : SubsonicBaseRequest(service, network, parent),
      service_(service),
      url_handler_(url_handler),
      timeouts_(new NetworkTimeouts(30000, this)),
      finished_(false),
      albums_requests_active_(0),
      album_songs_requests_active_(0),
      album_songs_requested_(0),
      album_songs_received_(0),
      album_covers_requests_active_(0),
      album_covers_requested_(0),
      album_covers_received_(0),
      no_results_(false),
      album_without_songs_received_(false) {}

SubsonicRequest::~SubsonicRequest() {

  AbortReplies(replies_);
  AbortReplies(album_cover_replies_);

}

void SubsonicRequest::AbortReplies(QList<QNetworkReply*> &replies) {

  // The replies are owned by the shared network access manager, which outlives this request, so they have to be aborted and deleted explicitly.
  while (!replies.isEmpty()) {
    QNetworkReply *reply = replies.takeFirst();
    QObject::disconnect(reply, nullptr, this, nullptr);
    if (reply->isRunning()) reply->abort();
    reply->deleteLater();
  }

}

void SubsonicRequest::Reset() {

  finished_ = false;

  albums_requests_queue_.clear();
  album_songs_requests_queue_.clear();
  album_cover_requests_queue_.clear();
  album_songs_requests_pending_.clear();
  album_covers_requests_sent_.clear();

  albums_requests_active_ = 0;
  album_songs_requests_active_ = 0;
  album_songs_requested_ = 0;
  album_songs_received_ = 0;
  album_covers_requests_active_ = 0;
  album_covers_requested_ = 0;
  album_covers_received_ = 0;

  songs_.clear();
  cover_urls_.clear();
  errors_.clear();
  no_results_ = false;
  album_without_songs_received_ = false;
  AbortReplies(replies_);
  AbortReplies(album_cover_replies_);

}

void SubsonicRequest::GetAlbums() {

  Q_EMIT UpdateStatus(tr("Retrieving albums..."));
  Q_EMIT UpdateProgress(0);
  AddAlbumsRequest();

}

void SubsonicRequest::AddAlbumsRequest(const int offset, const int size) {

  Request request;
  request.size = size;
  request.offset = offset;
  albums_requests_queue_.enqueue(request);
  if (albums_requests_active_ < kMaxConcurrentAlbumsRequests) FlushAlbumsRequests();

}

void SubsonicRequest::FlushAlbumsRequests() {

  while (!albums_requests_queue_.isEmpty() && albums_requests_active_ < kMaxConcurrentAlbumsRequests) {

    const Request request = albums_requests_queue_.dequeue();
    ++albums_requests_active_;

    ParamList params = ParamList() << Param(u"type"_s, u"alphabeticalByName"_s);
    if (request.size > 0) params << Param(u"size"_s, QString::number(request.size));
    if (request.offset > 0) params << Param(u"offset"_s, QString::number(request.offset));

    QNetworkReply *reply = CreateGetRequest(u"getAlbumList2"_s, params);
    replies_ << reply;
    QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, request]() { AlbumsReplyReceived(reply, request.offset, request.size); });
    timeouts_->AddReply(reply);

  }

}

void SubsonicRequest::AlbumsReplyReceived(QNetworkReply *reply, const int offset_requested, const int size_requested) {

  if (!replies_.contains(reply)) return;
  replies_.removeAll(reply);
  QObject::disconnect(reply, nullptr, this, nullptr);
  reply->deleteLater();

  --albums_requests_active_;

  int albums_received = 0;
  int albums_added = 0;
  const QScopeGuard finish_check = qScopeGuard([this, offset_requested, size_requested, &albums_received, &albums_added]() { AlbumsFinishCheck(offset_requested, size_requested, albums_received, albums_added); });

  if (finished_) return;

  const JsonObjectResult json_object_result = ParseJsonObject(reply);
  if (!json_object_result.success()) {
    Error(json_object_result.error_message);
    return;
  }

  QJsonObject json_object = json_object_result.json_object;
  if (json_object.isEmpty()) {
    return;
  }

  if (!json_object.contains("albumList"_L1) && !json_object.contains("albumList2"_L1)) {
    Error(u"Json reply is missing albumList."_s, json_object);
    return;
  }
  QJsonValue value_albumlist;
  if (json_object.contains("albumList"_L1)) value_albumlist = json_object["albumList"_L1];
  else if (json_object.contains("albumList2"_L1)) value_albumlist = json_object["albumList2"_L1];

  if (!value_albumlist.isObject()) {
    Error(u"Json album list is not an object."_s, value_albumlist);
    return;
  }
  json_object = value_albumlist.toObject();
  if (json_object.isEmpty()) {
    if (offset_requested == 0) no_results_ = true;
    return;
  }

  if (!json_object.contains("album"_L1)) {
    Error(u"Json album list does not contain album array."_s, json_object);
    return;
  }
  const QJsonValue json_album = json_object["album"_L1];
  if (json_album.isNull()) {
    if (offset_requested == 0) no_results_ = true;
    return;
  }
  if (!json_album.isArray()) {
    Error(u"Json album is not an array."_s, json_album);
    return;
  }
  const QJsonArray array_albums = json_album.toArray();

  if (array_albums.isEmpty()) {
    if (offset_requested == 0) no_results_ = true;
    return;
  }

  for (const QJsonValue &value_album : array_albums) {

    ++albums_received;

    if (!value_album.isObject()) {
      Error(u"Invalid Json reply, album is not an object."_s);
      continue;
    }
    const QJsonObject object_album = value_album.toObject();

    // The artist is optional in the Subsonic API.
    if (!object_album.contains("id"_L1)) {
      Error(u"Invalid Json reply, album object in array is missing ID."_s, object_album);
      continue;
    }

    if (!object_album.contains("album"_L1) && !object_album.contains("name"_L1)) {
      Error(u"Invalid Json reply, album object in array is missing album or name."_s, object_album);
      continue;
    }

    QString album_id = object_album["id"_L1].toString();
    if (album_id.isEmpty()) {
      album_id = QString::number(object_album["id"_L1].toInt());
    }

    const QString artist = object_album["artist"_L1].toString();
    QString album;
    if (object_album.contains("album"_L1)) album = object_album["album"_L1].toString();
    else if (object_album.contains("name"_L1)) album = object_album["name"_L1].toString();

    if (album_songs_requests_pending_.contains(album_id)) continue;

    Request request;
    request.album_id = album_id;
    request.album_artist = artist;
    album_songs_requests_pending_.insert(album_id, request);
    ++albums_added;

  }

}

void SubsonicRequest::AlbumsFinishCheck(const int offset, const int size, const int albums_received, const int albums_added) {

  if (finished_) return;

  // The next page is only requested when the albums received were new, a server which ignores the offset sends the same albums again, and would be asked for the next page forever.
  if (albums_received > 0 && albums_received >= size && albums_added > 0) {
    int offset_next = offset + albums_received;
    if (offset_next > 0) {
      AddAlbumsRequest(offset_next);
    }
  }

  if (!albums_requests_queue_.isEmpty() && albums_requests_active_ < kMaxConcurrentAlbumsRequests) FlushAlbumsRequests();

  if (albums_requests_queue_.isEmpty() && albums_requests_active_ <= 0) { // Albums list is finished, get songs for all albums.

    for (QHash<QString, Request>::const_iterator it = album_songs_requests_pending_.constBegin(); it != album_songs_requests_pending_.constEnd(); ++it) {
      const Request request = it.value();
      AddAlbumSongsRequest(request.artist_id, request.album_id, request.album_artist);
    }
    album_songs_requests_pending_.clear();

    if (album_songs_requested_ > 0) {
      if (album_songs_requested_ == 1) Q_EMIT UpdateStatus(tr("Retrieving songs for %1 album...").arg(album_songs_requested_));
      else Q_EMIT UpdateStatus(tr("Retrieving songs for %1 albums...").arg(album_songs_requested_));
      Q_EMIT ProgressSetMaximum(album_songs_requested_);
      Q_EMIT UpdateProgress(0);
    }
  }

  FinishCheck();

}

void SubsonicRequest::AddAlbumSongsRequest(const QString &artist_id, const QString &album_id, const QString &album_artist, const int offset) {

  Request request;
  request.artist_id = artist_id;
  request.album_id = album_id;
  request.album_artist = album_artist;
  request.offset = offset;
  album_songs_requests_queue_.enqueue(request);
  ++album_songs_requested_;
  if (album_songs_requests_active_ < kMaxConcurrentAlbumSongsRequests) FlushAlbumSongsRequests();

}

void SubsonicRequest::FlushAlbumSongsRequests() {

  while (!album_songs_requests_queue_.isEmpty() && album_songs_requests_active_ < kMaxConcurrentAlbumSongsRequests) {
    const Request request = album_songs_requests_queue_.dequeue();
    ++album_songs_requests_active_;
    QNetworkReply *reply = CreateGetRequest(u"getAlbum"_s, ParamList() << Param(u"id"_s, request.album_id));
    replies_ << reply;
    QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, request]() { AlbumSongsReplyReceived(reply, request.artist_id, request.album_id, request.album_artist); });
    timeouts_->AddReply(reply);
  }

}

void SubsonicRequest::AlbumSongsReplyReceived(QNetworkReply *reply, const QString &artist_id, const QString &album_id, const QString &album_artist) {

  if (!replies_.contains(reply)) return;
  replies_.removeAll(reply);
  QObject::disconnect(reply, nullptr, this, nullptr);
  reply->deleteLater();

  --album_songs_requests_active_;
  ++album_songs_received_;

  Q_EMIT UpdateProgress(album_songs_received_);

  const QScopeGuard finish_check = qScopeGuard([this]() { SongsFinishCheck(); });

  if (finished_) return;

  const JsonObjectResult json_object_result = ParseJsonObject(reply);
  if (!json_object_result.success()) {
    Error(json_object_result.error_message);
    return;
  }

  const QJsonObject &json_object = json_object_result.json_object;
  if (json_object.isEmpty()) {
    return;
  }

  if (!json_object.contains("album"_L1)) {
    Error(u"Json reply is missing album."_s, json_object);
    return;
  }
  const QJsonValue value_album = json_object["album"_L1];

  if (!value_album.isObject()) {
    Error(u"Json album is not an object."_s, value_album);
    return;
  }
  const QJsonObject object_album = value_album.toObject();

  // Albums without songs have no song array.
  if (!object_album.contains("song"_L1)) {
    album_without_songs_received_ = true;
    return;
  }
  const QJsonValue value_songs = object_album["song"_L1];
  if (!value_songs.isArray()) {
    Error(u"Json song is not an array."_s, object_album);
    return;
  }
  const QJsonArray array_songs = value_songs.toArray();
  if (array_songs.isEmpty()) {
    album_without_songs_received_ = true;
  }

  qint64 created = 0;
  if (object_album.contains("created"_L1)) {
    created = QDateTime::fromString(object_album["created"_L1].toString(), Qt::ISODate).toSecsSinceEpoch();
  }

  QString album_cover_id;
  if (object_album.contains("coverArt"_L1)) {
    if (object_album["coverArt"_L1].type() == QJsonValue::String) {
      album_cover_id = object_album["coverArt"_L1].toString();
    }
    else {
      album_cover_id = QString::number(object_album["coverArt"_L1].toInt());
    }
  }

  bool compilation = false;
  bool multidisc = false;
  SongList songs;
  for (const QJsonValue &value_song : array_songs) {

    if (!value_song.isObject()) {
      Error(u"Invalid Json reply, track is not a object."_s);
      continue;
    }
    const QJsonObject object_song = value_song.toObject();

    Song song(Song::Source::Subsonic);
    ParseSong(song, object_song, artist_id, album_id, album_artist, album_cover_id, created);
    if (!song.is_valid()) continue;
    if (song.disc() >= 2) multidisc = true;
    if (song.is_compilation()) compilation = true;
    songs << song;
  }

  for (Song song : std::as_const(songs)) {
    if (compilation) song.set_compilation_detected(true);
    if (!multidisc) {
      song.set_disc(0);
    }
    songs_.insert(song.song_id(), song);
  }

}

void SubsonicRequest::SongsFinishCheck() {

  if (finished_) return;

  if (!album_songs_requests_queue_.isEmpty() && album_songs_requests_active_ < kMaxConcurrentAlbumSongsRequests) FlushAlbumSongsRequests();

  if (download_album_covers() &&
      album_songs_requests_queue_.isEmpty() &&
      album_songs_requests_active_ <= 0 &&
      album_cover_requests_queue_.isEmpty() &&
      album_covers_received_ <= 0 &&
      album_covers_requests_sent_.isEmpty() &&
      album_songs_received_ >= album_songs_requested_) {
    GetAlbumCovers();
  }

  FinishCheck();

}

QString SubsonicRequest::ParseSong(Song &song, const QJsonObject &json_object, const QString &artist_id_requested, const QString &album_id_requested, const QString &album_artist, const QString &album_cover_id, const qint64 album_created) {

  Q_UNUSED(artist_id_requested);
  Q_UNUSED(album_id_requested);

  // The other values, like the size and duration, are optional in the Subsonic API.
  if (!json_object.contains("id"_L1) || !json_object.contains("title"_L1)) {
    Error(u"Invalid Json reply, song is missing ID or title."_s, json_object);
    return QString();
  }

  QString song_id;
  if (json_object["id"_L1].type() == QJsonValue::String) {
    song_id = json_object["id"_L1].toString();
  }
  else {
    song_id = QString::number(json_object["id"_L1].toInt());
  }

  QString album_id;
  if (json_object.contains("albumId"_L1)) {
    if (json_object["albumId"_L1].type() == QJsonValue::String) {
      album_id = json_object["albumId"_L1].toString();
    }
    else {
      album_id = QString::number(json_object["albumId"_L1].toInt());
    }
  }

  QString artist_id;
  if (json_object.contains("artistId"_L1)) {
    if (json_object["artistId"_L1].type() == QJsonValue::String) {
      artist_id = json_object["artistId"_L1].toString();
    }
    else {
      artist_id = QString::number(json_object["artistId"_L1].toInt());
    }
  }

  QString title = json_object["title"_L1].toString();

  QString album;
  if (json_object.contains("album"_L1)) {
    album = json_object["album"_L1].toString();
  }
  QString artist;
  if (json_object.contains("artist"_L1)) {
    artist = json_object["artist"_L1].toString();
  }

  int size = 0;
  if (json_object["size"_L1].type() == QJsonValue::String) {
    size = json_object["size"_L1].toString().toInt();
  }
  else {
    size = json_object["size"_L1].toInt();
  }

  // The duration is in seconds, some servers send it with decimals, which toInt() returns as 0.
  double duration_sec = 0.0;
  if (json_object["duration"_L1].type() == QJsonValue::String) {
    duration_sec = json_object["duration"_L1].toString().toDouble();
  }
  else {
    duration_sec = json_object["duration"_L1].toDouble();
  }
  const qint64 duration = static_cast<qint64>(std::llround(duration_sec * static_cast<double>(kNsecPerSec)));

  int bitrate = 0;
  if (json_object.contains("bitRate"_L1)) {
    if (json_object["bitRate"_L1].type() == QJsonValue::String) {
      bitrate = json_object["bitRate"_L1].toString().toInt();
    }
    else {
      bitrate = json_object["bitRate"_L1].toInt();
    }
  }

  QString file_suffix;
  if (json_object.contains("suffix"_L1)) {
    file_suffix = json_object["suffix"_L1].toString();
  }

  QString mimetype;
  if (json_object.contains("contentType"_L1)) {
    mimetype = json_object["contentType"_L1].toString();
  }

  int year = 0;
  if (json_object.contains("year"_L1)) {
    if (json_object["year"_L1].type() == QJsonValue::String) {
      year = json_object["year"_L1].toString().toInt();
    }
    else {
      year = json_object["year"_L1].toInt();
    }
  }

  int disc = 0;
  if (json_object.contains("discNumber"_L1)) {
    if (json_object["discNumber"_L1].type() == QJsonValue::String) {
      disc = json_object["discNumber"_L1].toString().toInt();
    }
    else {
      disc = json_object["discNumber"_L1].toInt();
    }
  }

  int track = 0;
  if (json_object.contains("track"_L1)) {
    if (json_object["track"_L1].type() == QJsonValue::String) {
      track = json_object["track"_L1].toString().toInt();
    }
    else {
      track = json_object["track"_L1].toInt();
    }
  }

  QString genre;
  if (json_object.contains("genre"_L1)) genre = json_object["genre"_L1].toString();

  // OpenSubsonic: musicBrainzId on a song is the MusicBrainz recording ID.
  QString musicbrainz_recording_id;
  if (json_object.contains("musicBrainzId"_L1)) musicbrainz_recording_id = json_object["musicBrainzId"_L1].toString();

  QString cover_id;
  if (use_album_id_for_album_covers() && !album_cover_id.isEmpty()) {
    cover_id = album_cover_id;
  }
  else if (json_object.contains("coverArt"_L1)) {
    if (json_object["coverArt"_L1].type() == QJsonValue::String) {
      cover_id = json_object["coverArt"_L1].toString();
    }
    else {
      cover_id = QString::number(json_object["coverArt"_L1].toInt());
    }
  }

  qint64 created = 0;
  if (json_object.contains("created"_L1)) {
    created = QDateTime::fromString(json_object["created"_L1].toString(), Qt::ISODate).toSecsSinceEpoch();
  }
  else {
    created = album_created;
  }

  QUrl url;
  url.setScheme(url_handler_->scheme());
  url.setPath(song_id);

  QUrl cover_url;
  if (!cover_id.isEmpty()) {
    if (cover_urls_.contains(cover_id)) {
      cover_url = cover_urls_[cover_id];
    }
    else {
      cover_url = CreateUrl(server_url(), auth_method(), username(), password(), u"getCoverArt"_s, ParamList() << Param(u"id"_s, cover_id));
      cover_urls_.insert(cover_id, cover_url);
    }
  }

  // The suffix of the file is used first, since the MIME type can be the same for different file types, like audio/ogg for both Vorbis and Opus.
  Song::FileType filetype = Song::FiletypeByExtension(file_suffix);
  if (filetype == Song::FileType::Unknown) {
    filetype = Song::FileType::Stream;
  }
  if (filetype == Song::FileType::Stream && !mimetype.isEmpty()) {
    QMimeDatabase mimedb;
    const QStringList suffixes = mimedb.mimeTypeForName(mimetype).suffixes();
    for (const QString &suffix : suffixes) {
      filetype = Song::FiletypeByExtension(suffix);
      if (filetype != Song::FileType::Unknown) break;
    }
    if (filetype == Song::FileType::Unknown) {
      qLog(Debug) << "Subsonic: Unknown mimetype" << mimetype;
      filetype = Song::FileType::Stream;
    }
  }

  song.set_source(Song::Source::Subsonic);
  song.set_song_id(song_id);
  if (!album_id.isEmpty()) song.set_album_id(album_id);
  if (!artist_id.isEmpty()) song.set_artist_id(artist_id);
  if (!album_artist.isEmpty()) song.set_albumartist(album_artist);
  song.set_album(album);
  song.set_artist(artist);
  song.set_title(title);
  if (track > 0) song.set_track(track);
  if (disc > 0) song.set_disc(disc);
  if (year > 0) song.set_year(year);
  song.set_url(url);
  song.set_length_nanosec(duration);
  if (cover_url.isValid()) song.set_art_automatic(cover_url);
  song.set_genre(genre);
  if (!musicbrainz_recording_id.isEmpty()) song.set_musicbrainz_recording_id(musicbrainz_recording_id);
  song.set_directory_id(0);
  song.set_filetype(filetype);
  song.set_filesize(size);
  song.set_mtime(created);
  song.set_ctime(created);
  song.set_bitrate(bitrate);
  song.set_valid(true);

  return song_id;

}

void SubsonicRequest::GetAlbumCovers() {

  const SongList songs = songs_.values();
  for (const Song &song : songs) {
    if (!song.art_automatic().isEmpty()) AddAlbumCoverRequest(song);
  }
  FlushAlbumCoverRequests();

  if (album_covers_requested_ == 1) Q_EMIT UpdateStatus(tr("Retrieving album cover for %1 album...").arg(album_covers_requested_));
  else Q_EMIT UpdateStatus(tr("Retrieving album covers for %1 albums...").arg(album_covers_requested_));
  Q_EMIT ProgressSetMaximum(album_covers_requested_);
  Q_EMIT UpdateProgress(0);

}

void SubsonicRequest::AddAlbumCoverRequest(const Song &song) {

  const QUrl cover_url = song.art_automatic();

  if (!cover_url.isValid()) {
    return;
  }

  QUrlQuery cover_url_query(cover_url);

  if (!cover_url_query.hasQueryItem(u"id"_s)) {
    return;
  }

  QString cover_id = cover_url_query.queryItemValue(u"id"_s);

  if (album_covers_requests_sent_.contains(cover_id)) {
    album_covers_requests_sent_.insert(cover_id, song.song_id());
    return;
  }

  QString cover_path = Song::ImageCacheDir(Song::Source::Subsonic);
  QDir dir(cover_path);
  if (!dir.exists()) dir.mkpath(cover_path);

  AlbumCoverRequest request;
  request.album_id = song.album_id();
  request.cover_id = cover_id;
  request.url = cover_url;
  // The cover ID comes from the server.
  request.filename = cover_path + QLatin1Char('/') + CoverUtils::FilenameFromId(cover_id) + ".jpg"_L1;
  if (request.filename.isEmpty()) return;

  album_covers_requests_sent_.insert(cover_id, song.song_id());
  ++album_covers_requested_;

  album_cover_requests_queue_.enqueue(request);

}

void SubsonicRequest::FlushAlbumCoverRequests() {

  while (!album_cover_requests_queue_.isEmpty() && album_covers_requests_active_ < kMaxConcurrentAlbumCoverRequests) {

    const AlbumCoverRequest request = album_cover_requests_queue_.dequeue();
    ++album_covers_requests_active_;

    QNetworkRequest network_request(request.url);
    network_request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    network_request.setAttribute(QNetworkRequest::Http2AllowedAttribute, http2());
    network_request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    network_request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);

    if (!verify_certificate()) {
      QSslConfiguration sslconfig = QSslConfiguration::defaultConfiguration();
      sslconfig.setPeerVerifyMode(QSslSocket::VerifyNone);
      network_request.setSslConfiguration(sslconfig);
    }

    QNetworkReply *reply = network_->get(network_request);
    album_cover_replies_ << reply;
    QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, request]() { AlbumCoverReceived(reply, request); });
    timeouts_->AddReply(reply);

  }

}

void SubsonicRequest::AlbumCoverReceived(QNetworkReply *reply, const AlbumCoverRequest &request) {

  if (album_cover_replies_.contains(reply)) {
    album_cover_replies_.removeAll(reply);
    QObject::disconnect(reply, nullptr, this, nullptr);
    reply->deleteLater();
  }
  else {
    AlbumCoverFinishCheck();
    return;
  }

  --album_covers_requests_active_;
  ++album_covers_received_;

  if (finished_) return;

  Q_EMIT UpdateProgress(album_covers_received_);

  if (!album_covers_requests_sent_.contains(request.cover_id)) {
    AlbumCoverFinishCheck();
    return;
  }

  if (reply->error() != QNetworkReply::NoError) {
    Warn(QStringLiteral("%1 (%2) for %3").arg(Utilities::RedactUrls(reply->errorString(), reply->url()), QString::number(reply->error()), Utilities::UrlForLog(request.url)));
    if (album_covers_requests_sent_.contains(request.cover_id)) album_covers_requests_sent_.remove(request.cover_id);
    AlbumCoverFinishCheck();
    return;
  }

  if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) {
    Warn(QStringLiteral("Received HTTP code %1 for %2.").arg(QString::number(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt()), Utilities::UrlForLog(request.url)));
    if (album_covers_requests_sent_.contains(request.cover_id)) album_covers_requests_sent_.remove(request.cover_id);
    AlbumCoverFinishCheck();
    return;
  }

  const QString mimetype = Utilities::MimeTypeFromContentType(reply->header(QNetworkRequest::ContentTypeHeader).toString());
  if (!ImageUtils::IsSupportedImageType(mimetype)) {
    Warn(QStringLiteral("Unsupported mimetype for image reader %1 for %2").arg(mimetype, Utilities::UrlForLog(request.url)));
    if (album_covers_requests_sent_.contains(request.cover_id)) album_covers_requests_sent_.remove(request.cover_id);
    AlbumCoverFinishCheck();
    return;
  }

  const QByteArray data = reply->readAll();
  if (data.isEmpty()) {
    Warn(QStringLiteral("Received empty image data for %1").arg(Utilities::UrlForLog(request.url)));
    if (album_covers_requests_sent_.contains(request.cover_id)) album_covers_requests_sent_.remove(request.cover_id);
    AlbumCoverFinishCheck();
    return;
  }

  QByteArrayList format_list = QImageReader::imageFormatsForMimeType(mimetype.toUtf8());
  char *format = nullptr;
  if (!format_list.isEmpty()) {
    format = format_list[0].data();
  }

  QImage image;
  if (image.loadFromData(data, format)) {
    if (image.save(request.filename, format)) {
      while (album_covers_requests_sent_.contains(request.cover_id)) {
        const QString song_id = album_covers_requests_sent_.take(request.cover_id);
        if (songs_.contains(song_id)) {
          songs_[song_id].set_art_automatic(QUrl::fromLocalFile(request.filename));
        }
      }
    }
    else {
      Warn(QStringLiteral("Error saving image data to %1.").arg(request.filename));
      if (album_covers_requests_sent_.contains(request.cover_id)) album_covers_requests_sent_.remove(request.cover_id);
    }
  }
  else {
    Warn(QStringLiteral("Error decoding image data from %1.").arg(Utilities::UrlForLog(request.url)));
    if (album_covers_requests_sent_.contains(request.cover_id)) album_covers_requests_sent_.remove(request.cover_id);
  }

  AlbumCoverFinishCheck();

}

void SubsonicRequest::AlbumCoverFinishCheck() {

  if (!album_cover_requests_queue_.isEmpty() && album_covers_requests_active_ < kMaxConcurrentAlbumCoverRequests) {
    FlushAlbumCoverRequests();
  }

  FinishCheck();

}

void SubsonicRequest::FinishCheck() {

  if (!finished_ &&
      albums_requests_queue_.isEmpty() &&
      album_songs_requests_queue_.isEmpty() &&
      album_cover_requests_queue_.isEmpty() &&
      album_songs_requests_pending_.isEmpty() &&
      album_covers_requests_sent_.isEmpty() &&
      albums_requests_active_ <= 0 &&
      album_songs_requests_active_ <= 0 &&
      album_songs_received_ >= album_songs_requested_ &&
      album_covers_requests_active_ <= 0 &&
      album_covers_received_ >= album_covers_requested_) {
    finished_ = true;
    if (no_results_ && songs_.isEmpty()) {
      Q_EMIT Results(SongMap(), QString());
    }
    else {
      if (songs_.isEmpty() && errors_.isEmpty()) {
        // Albums without songs are a valid result, it's only unknown why there are no songs when no album was received.
        if (album_without_songs_received_) {
          Q_EMIT Results(SongMap(), QString());
        }
        else {
          Q_EMIT Results(songs_, tr("Unknown error"));
        }
      }
      else {
        Q_EMIT Results(songs_, Utilities::StringListToHTML(errors_));
      }
    }

  }

}

void SubsonicRequest::Error(const QString &error, const QVariant &debug) {

  if (!error.isEmpty()) {
    qLog(Error) << "Subsonic:" << error;
    errors_ << error;
  }
  if (debug.isValid()) qLog(Debug) << debug;

}

void SubsonicRequest::Warn(const QString &error, const QVariant &debug) {

  qLog(Warning) << "Subsonic:" << error;
  if (debug.isValid()) qLog(Debug) << debug;

}
