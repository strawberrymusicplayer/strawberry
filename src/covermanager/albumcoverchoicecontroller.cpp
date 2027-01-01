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

#include "config.h"

#include <algorithm>
#include <utility>
#include <memory>
#include <optional>

#include <QtGlobal>
#include <QGuiApplication>
#include <QtConcurrentRun>
#include <QFuture>
#include <QFutureWatcher>
#include <QThreadPool>
#include <QScreen>
#include <QSize>
#include <QWidget>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QSaveFile>
#include <QBuffer>
#include <QFileInfo>
#include <QMimeData>
#include <QSet>
#include <QMap>
#include <QHash>
#include <QList>
#include <QVariant>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QImage>
#include <QImageReader>
#include <QImageWriter>
#include <QPixmap>
#include <QIcon>
#include <QRect>
#include <QFileDialog>
#include <QMessageBox>
#include <QLabel>
#include <QAction>
#include <QActionGroup>
#include <QMenu>
#include <QSettings>
#include <QtEvents>

#include "constants/filefilterconstants.h"
#include "constants/coverssettings.h"
#include "utilities/fileutils.h"
#include "utilities/strutils.h"
#include "utilities/mimeutils.h"
#include "utilities/coveroptions.h"
#include "utilities/coverutils.h"
#include "utilities/imageutils.h"
#include "dialogs/deleteconfirmationdialog.h"
#include "core/logging.h"
#include "core/song.h"
#include "core/iconloader.h"
#include "core/settings.h"
#include "tagger/taggerclient.h"
#include "collection/collectionbackend.h"
#include "streaming/streamingservices.h"
#include "streaming/streamingservice.h"
#include "albumcoverchoicecontroller.h"
#include "albumcoverfetcher.h"
#include "albumcoverloader.h"
#include "albumcoversearcher.h"
#include "albumcoverimageresult.h"
#include "coverfromurldialog.h"
#include "currentalbumcoverloader.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;


AlbumCoverChoiceController::AlbumCoverChoiceController(QWidget *parent)
    : QWidget(parent),
      cover_searcher_(nullptr),
      cover_fetcher_(nullptr),
      save_file_dialog_(nullptr),
      cover_from_url_dialog_(nullptr),
      cover_from_file_(nullptr),
      cover_to_file_(nullptr),
      cover_from_url_(nullptr),
      search_for_cover_(nullptr),
      separator1_(nullptr),
      unset_cover_(nullptr),
      delete_cover_(nullptr),
      clear_cover_(nullptr),
      separator2_(nullptr),
      show_cover_(nullptr),
      search_cover_auto_(nullptr),
      cover_save_thread_pool_(new QThreadPool(this)),
      last_cover_save_id_(0),
      save_embedded_cover_override_(false) {

  cover_save_thread_pool_->setMaxThreadCount(1);

  cover_from_file_ = new QAction(IconLoader::Load(u"document-open"_s), tr("Load cover from disk..."), this);
  cover_to_file_ = new QAction(IconLoader::Load(u"document-save"_s), tr("Save cover to disk..."), this);
  cover_from_url_ = new QAction(IconLoader::Load(u"download"_s), tr("Load cover from URL..."), this);
  search_for_cover_ = new QAction(IconLoader::Load(u"search"_s), tr("Search for album covers..."), this);
  unset_cover_ = new QAction(IconLoader::Load(u"list-remove"_s), tr("Unset cover"), this);
  delete_cover_ = new QAction(IconLoader::Load(u"list-remove"_s), tr("Delete cover"), this);
  clear_cover_ = new QAction(IconLoader::Load(u"list-remove"_s), tr("Clear cover"), this);
  separator1_ = new QAction(this);
  separator1_->setSeparator(true);
  show_cover_ = new QAction(IconLoader::Load(u"zoom-in"_s), tr("Show fullsize..."), this);

  search_cover_auto_ = new QAction(tr("Search automatically"), this);
  search_cover_auto_->setCheckable(true);
  search_cover_auto_->setChecked(false);

  separator2_ = new QAction(this);
  separator2_->setSeparator(true);

  ReloadSettings();

}

AlbumCoverChoiceController::~AlbumCoverChoiceController() = default;

void AlbumCoverChoiceController::Init(const SharedPtr<NetworkAccessManager> network,
                                      const SharedPtr<TaggerClient> tagger_client,
                                      const SharedPtr<CollectionBackend> collection_backend,
                                      const SharedPtr<AlbumCoverLoader> albumcover_loader,
                                      const SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader,
                                      const SharedPtr<CoverProviders> cover_providers,
                                      const SharedPtr<StreamingServices> streaming_services) {

  network_ = network;
  tagger_client_ = tagger_client;
  collection_backend_ = collection_backend;
  current_albumcover_loader_ = current_albumcover_loader;
  streaming_services_ = streaming_services;

  cover_fetcher_ = new AlbumCoverFetcher(cover_providers, network, this);
  cover_searcher_ = new AlbumCoverSearcher(QIcon(u":/pictures/cdcase.png"_s), albumcover_loader, this);
  cover_searcher_->Init(cover_fetcher_);

  QObject::connect(cover_fetcher_, &AlbumCoverFetcher::AlbumCoverFetched, this, &AlbumCoverChoiceController::AlbumCoverFetched);

}

void AlbumCoverChoiceController::ReloadSettings() {

  Settings s;
  s.beginGroup(CoversSettings::kSettingsGroup);
  cover_options_.cover_type = static_cast<CoverOptions::CoverType>(s.value(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Cache)).toInt());
  cover_options_.cover_filename = static_cast<CoverOptions::CoverFilename>(s.value(CoversSettings::kSaveFilename, static_cast<int>(CoverOptions::CoverFilename::Pattern)).toInt());
  cover_options_.cover_pattern = s.value(CoversSettings::kSavePattern, QLatin1String(CoversSettings::kDefaultSavePattern)).toString();
  cover_options_.cover_overwrite = s.value(CoversSettings::kSaveOverwrite, CoversSettings::kDefaultSaveOverwrite).toBool();
  cover_options_.cover_lowercase = s.value(CoversSettings::kSaveLowercase, CoversSettings::kDefaultSaveLowercase).toBool();
  cover_options_.cover_replace_spaces = s.value(CoversSettings::kSaveReplaceSpaces, CoversSettings::kDefaultSaveReplaceSpaces).toBool();
  s.endGroup();

  cover_types_ = AlbumCoverLoaderOptions::LoadTypes();

}

// Returns QAction* for every operation implemented by this controller.
// The list contains QAction* for:
// 1. loading cover from file
// 2. loading cover from URL
// 3. searching for cover using last.fm
// 4. unsetting the cover manually
// 5. showing the cover in original size
QList<QAction*> AlbumCoverChoiceController::GetAllActions() {

  return QList<QAction*>() << show_cover_
                           << cover_to_file_
                           << separator1_
                           << cover_from_file_
                           << cover_from_url_
                           << search_for_cover_
                           << separator2_
                           << unset_cover_
                           << clear_cover_
                           << delete_cover_;

}

// Lets the user choose a cover from disk. If no cover will be chosen or the chosen cover will not be a proper image, this returns an empty string.
// Otherwise, the path to the chosen cover will be returned.
AlbumCoverImageResult AlbumCoverChoiceController::LoadImageFromFile(Song &song) {

  if (!song.url().isValid() || !song.url().isLocalFile()) {
    return AlbumCoverImageResult();
  }

  QString cover_file = QFileDialog::getOpenFileName(this, tr("Load cover from disk"), GetInitialPathForFileDialog(song, QString()), tr(kLoadImageFileFilter) + u";;"_s + tr(kAllFilesFilterSpec));
  if (cover_file.isEmpty()) return AlbumCoverImageResult();

  return LoadImageFromFile(cover_file);

}

AlbumCoverImageResult AlbumCoverChoiceController::LoadImageFromFile(const QString &cover_file) {

  QFile file(cover_file);
  if (!file.open(QIODevice::ReadOnly)) {
    qLog(Error) << "Failed to open cover file" << cover_file << "for reading:" << file.errorString();
    Q_EMIT Error(tr("Failed to open cover file %1 for reading: %2").arg(cover_file, file.errorString()));
    return AlbumCoverImageResult();
  }
  AlbumCoverImageResult result;
  result.image_data = file.readAll();
  file.close();
  if (result.image_data.isEmpty()) {
    qLog(Error) << "Cover file" << cover_file << "is empty.";
    Q_EMIT Error(tr("Cover file %1 is empty.").arg(cover_file));
    return AlbumCoverImageResult();
  }

  // A result with only the data would be used as a cover, and saved to the tags.
  if (!result.image.loadFromData(result.image_data)) {
    qLog(Error) << "Failed to load image from cover file" << cover_file;
    Q_EMIT Error(tr("Failed to load image from cover file %1.").arg(cover_file));
    return AlbumCoverImageResult();
  }

  result.cover_url = QUrl::fromLocalFile(cover_file);
  result.mime_type = Utilities::MimeTypeFromData(result.image_data);

  return result;

}

// Loads the dropped image, a file is preferred, since it has the original image data.
AlbumCoverImageResult AlbumCoverChoiceController::LoadImageFromDrop(const QDropEvent *e) {

  const QList<QUrl> urls = e->mimeData()->urls();
  for (const QUrl &url : urls) {
    const QString filename = url.toLocalFile();
    if (IsKnownImageExtension(QFileInfo(filename).suffix().toLower())) {
      return LoadImageFromFile(filename);
    }
  }

  if (e->mimeData()->hasImage()) {
    return AlbumCoverImageResult(qvariant_cast<QImage>(e->mimeData()->imageData()));
  }

  return AlbumCoverImageResult();

}

// Compilations in the collection are listed without an album artist in the album cover manager, the collection finds the songs by the album then.
bool AlbumCoverChoiceController::CanChangeAlbumCover(const Song &song) {
  return song.url().isValid() && song.url().isLocalFile() && !song.album().isEmpty() && (song.source() == Song::Source::Collection || !song.effective_albumartist().isEmpty());
}

QUrl AlbumCoverChoiceController::LoadCoverFromFile(Song &song) {

  if (!CanChangeAlbumCover(song)) return QUrl();

  QString cover_file = QFileDialog::getOpenFileName(this, tr("Load cover from disk"), GetInitialPathForFileDialog(song, QString()), tr(kLoadImageFileFilter) + u";;"_s + tr(kAllFilesFilterSpec));
  if (cover_file.isEmpty() || QImage(cover_file).isNull()) return QUrl();

  switch (get_save_album_cover_type()) {
    case CoverOptions::CoverType::Embedded:
      if (song.save_embedded_cover_supported()) {
        SaveCoverEmbeddedToCollectionSongs(song, cover_file);
        return QUrl();
      }
      [[fallthrough]];
    case CoverOptions::CoverType::Cache:
    case CoverOptions::CoverType::Album:{
      const QUrl cover_url = QUrl::fromLocalFile(cover_file);
      SaveArtManualToSong(song, cover_url);
      return cover_url;
    }
  }

  return QUrl();

}

// Shows a dialog that allows user to save the given image on disk.
// The image is supposed to be the cover of the given song's album.
// The cover is copied, since the caller's cover can be replaced while the dialog is open, like when the next song starts, then that cover would be saved instead.
void AlbumCoverChoiceController::SaveCoverToFileManual(const Song &song, const AlbumCoverImageResult result) {  // clazy:exclude=function-args-by-ref

  const QString initial_file_name = QLatin1Char('/') + CoverUtils::AlbumCoverFilename(song.effective_albumartist(), song.effective_album().isEmpty() ? tr("unknown") : song.effective_album(), u"jpg"_s);

  QString save_filename = QFileDialog::getSaveFileName(this, tr("Save album cover"), GetInitialPathForFileDialog(song, initial_file_name), tr(kSaveImageFileFilter) + u";;"_s + tr(kAllFilesFilterSpec));

  if (save_filename.isEmpty()) return;

  SaveCoverToChosenFile(save_filename, result);

}

// Saves the cover to the file chosen in the file dialog, which asked before overwriting it.
// Without a file extension, ".jpg" is added, and the user is asked before overwriting that file, since the file dialog didn't ask about it.
// With a file extension of an image format which can't be written, the cover is saved as JPEG to the chosen file, so a file the user wasn't asked about isn't overwritten.
// Returns false when the cover wasn't saved.
bool AlbumCoverChoiceController::SaveCoverToChosenFile(const QString &filename, const AlbumCoverImageResult &result) {

  QString save_filename = filename;
  QFileInfo fileinfo(save_filename);
  if (fileinfo.suffix().isEmpty()) {
    save_filename.append(".jpg"_L1);
    fileinfo.setFile(save_filename);
    // The file dialog only asked about overwriting the file without the extension.
    if (fileinfo.exists()) {
      const QMessageBox::StandardButton button = QMessageBox::question(this, tr("Save album cover"), tr("The file %1 already exists. Do you want to replace it?").arg(fileinfo.fileName()), QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
      if (button != QMessageBox::Yes) return false;
    }
  }

  // The image format is chosen by the file extension, JPEG is used when that format can't be written, the file is kept, since the file dialog asked about overwriting it.
  const QByteArray suffix = fileinfo.suffix().toUtf8().toLower();
  const QByteArray format = QImageWriter::supportedImageFormats().contains(suffix) ? suffix : QByteArray("jpg");

  if (result.is_jpeg() && (format == "jpg" || format == "jpeg")) {
    return SaveCoverDataToFile(save_filename, result.image_data);
  }

  QImage image = result.image;
  if (image.isNull() && !result.image_data.isEmpty()) {
    image.loadFromData(result.image_data);
  }
  if (format == "jpg" || format == "jpeg") {
    image = ImageUtils::RemoveTransparency(image);
  }
  QByteArray image_data;
  QBuffer buffer(&image_data);
  if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, format.constData())) {
    qLog(Error) << "Failed writing cover to file" << save_filename;
    Q_EMIT Error(tr("Failed writing cover to file %1.").arg(save_filename));
    return false;
  }
  buffer.close();

  return SaveCoverDataToFile(save_filename, image_data);

}

// Shows an error and returns false when the cover wasn't saved, an existing file is only replaced when the whole cover is written.
bool AlbumCoverChoiceController::SaveCoverDataToFile(const QString &filename, const QByteArray &image_data) {

  QSaveFile file(filename);
  if (!file.open(QIODevice::WriteOnly)) {
    qLog(Error) << "Failed to open cover file" << filename << "for writing:" << file.errorString();
    Q_EMIT Error(tr("Failed to open cover file %1 for writing: %2").arg(filename, file.errorString()));
    return false;
  }

  if (file.write(image_data) != image_data.size() || !file.commit()) {
    qLog(Error) << "Failed to write cover to file" << filename << file.errorString();
    Q_EMIT Error(tr("Failed to write cover to file %1: %2").arg(filename, file.errorString()));
    return false;
  }

  return true;

}

QString AlbumCoverChoiceController::GetInitialPathForFileDialog(const Song &song, const QString &filename) {

  // Art automatic is first to show user which cover the album may be using now;
  // The song is using it if there's no manual path but we cannot use manual path here because it can contain cached paths
  if (song.art_automatic_is_valid()) {
    return song.art_automatic().toLocalFile();
  }

  // If no automatic art, start in the song's folder
  if (!song.url().isEmpty() && song.url().isValid() && song.url().isLocalFile() && song.url().toLocalFile().contains(u'/')) {
    return song.url().toLocalFile().section(u'/', 0, -2) + filename;
  }

  return QDir::home().absolutePath() + filename;

}

// Downloads the cover from an URL given by user.
// This returns the downloaded image or null image if something went wrong for example when user cancelled the dialog.
void AlbumCoverChoiceController::LoadCoverFromURL(Song &song) {

  if (!CanChangeAlbumCover(song)) return;

  const AlbumCoverImageResult result = LoadImageFromURL();
  if (!result.image.isNull()) {
    SaveCoverAutomatic(song, result);
  }

}

AlbumCoverImageResult AlbumCoverChoiceController::LoadImageFromURL() {

  if (!cover_from_url_dialog_) { cover_from_url_dialog_ = new CoverFromURLDialog(network_, this); }

  return cover_from_url_dialog_->Exec();

}

// Lets the user choose a cover among all that have been found on last.fm.
// Returns the chosen cover or null cover if user didn't choose anything.
void AlbumCoverChoiceController::SearchForCover(Song &song) {

  if (!CanChangeAlbumCover(song)) return;

  // Get something sensible to stick in the search box
  AlbumCoverImageResult result = SearchForImage(song);
  if (result.is_valid()) {
    SaveCoverAutomatic(song, result);
  }

}

AlbumCoverImageResult AlbumCoverChoiceController::SearchForImage(Song &song) {

  if (!CanChangeAlbumCover(song)) return AlbumCoverImageResult();

  QString album = song.effective_album();
  album = Song::AlbumRemoveDiscMisc(album);

  // Get something sensible to stick in the search box
  return cover_searcher_->Exec(song.cover_albumartist(), album);

}

void AlbumCoverChoiceController::UnsetCover(Song &song) {

  if (!CanChangeAlbumCover(song)) return;

  UnsetAlbumCoverForSong(song);

}

void AlbumCoverChoiceController::ClearCover(Song &song) {

  if (!CanChangeAlbumCover(song)) return;

  ClearAlbumCoverForSong(song);

}

// Physically deletes associated album covers from disk.
// The cover files outside the album cover cache directory are only deleted when they are in the confirmed files from ConfirmDeleteCover(), and unchanged since.
// When a cover file changed, nothing of the cover is deleted, and false is returned.
// With the URLs of the files of an album listed in the album cover manager, the embedded cover is only removed from those files, the other songs of the album, like copies in another file type, are listed as another album, and keep it.
bool AlbumCoverChoiceController::DeleteCover(Song &song, const bool unset, const ConfirmedCoverFiles &confirmed_files, const QList<QUrl> &urls) {

  if (!CanChangeAlbumCover(song)) return false;

  if (!CanDeleteCovers(SongList() << song, confirmed_files)) return false;

  if (song.art_embedded() && song.save_embedded_cover_supported()) {
    if (urls.isEmpty()) {
      SaveCoverEmbeddedToCollectionSongs(song, AlbumCoverImageResult());
    }
    else {
      const QSet<QUrl> unique_urls(urls.begin(), urls.end());
      for (const QUrl &url : unique_urls) {
        Song file_song = song;
        file_song.set_url(url);
        SaveCoverEmbeddedToSong(file_song, QString(), QByteArray());
      }
    }
  }

  const QList<QUrl> art_urls = QList<QUrl>() << song.art_automatic() << song.art_manual();
  const QList<QUrl> replaced_cover_urls = ReplacedCoversInCache(song, urls);
  bool success = true;

  if (DeleteCoverFile(song.source(), song.art_automatic(), confirmed_files)) {
    song.clear_art_automatic();
  }
  else {
    success = false;
  }

  if (DeleteCoverFile(song.source(), song.art_manual(), confirmed_files)) {
    song.clear_art_manual();
  }
  else {
    success = false;
  }

  for (const QUrl &replaced_cover_url : replaced_cover_urls) {
    if (!DeleteCoverFile(song.source(), replaced_cover_url, confirmed_files)) success = false;
  }

  if (success) {
    if (unset) UnsetCover(song);
    else if (urls.isEmpty()) ClearCover(song);
    else ClearDeletedAlbumCover(song, urls, art_urls);
  }

  return success;

}

bool AlbumCoverChoiceController::IsInCoverCache(const Song::Source source, const QString &filename) {

  // The canonical path is empty when the cache directory doesn't exist, then every file would be in the cache.
  const QString cache_dir = QDir(Song::ImageCacheDir(source)).canonicalPath();
  if (cache_dir.isEmpty()) return false;

  // The canonical path of the directory, so a cache file through a symbolic link to the cache directory is handled as a cache file.
  // The filename itself is kept, since deleting a symbolic link deletes the link, not the file it links to.
  const QFileInfo fileinfo(filename);
  const QString canonical_filename = QDir(fileinfo.path()).canonicalPath() + u'/' + fileinfo.fileName();

#ifdef Q_OS_WIN
  constexpr Qt::CaseSensitivity case_sensitivity = Qt::CaseInsensitive;
#else
  constexpr Qt::CaseSensitivity case_sensitivity = Qt::CaseSensitive;
#endif

  return canonical_filename.startsWith(cache_dir + u'/', case_sensitivity);

}

// Returns the cover files which DeleteCover() deletes for the songs outside the album cover cache directory, like the album directory, since these can be the user's own images.
QStringList AlbumCoverChoiceController::CoverFilesOutsideCache(const SongList &songs) {

  QStringList filenames;
  for (const Song &song : songs) {
    for (const QUrl &url : {song.art_automatic(), song.art_manual()}) {
      if (!url.isValid() || !url.isLocalFile()) continue;
      const QString filename = url.toLocalFile();
      if (!QFile::exists(filename) || filenames.contains(filename) || IsInCoverCache(song.source(), filename)) continue;
      filenames << filename;
    }
  }

  return filenames;

}

// Returns the cover files of the songs which are also used by other discs of the album, the discs can share a cover file, like a cover file in the album directory.
QStringList AlbumCoverChoiceController::CoverFilesOfOtherDiscs(const SongList &songs) const {

  // The songs are grouped by album first, so a cover file shared only by the given discs is not returned.
  QMap<std::pair<QString, QString>, QSet<int>> albums;
  QSet<QUrl> cover_urls;
  for (const Song &song : songs) {
    if (song.source() != Song::Source::Collection) continue;
    albums[std::make_pair(song.collection_albumartist(), song.album())].insert(std::max(0, song.disc()));
    for (const QUrl &url : {song.art_automatic(), song.art_manual()}) {
      if (url.isValid() && url.isLocalFile()) cover_urls << url;
    }
  }
  if (cover_urls.isEmpty()) return QStringList();

  QStringList filenames;
  for (auto it = albums.constBegin(); it != albums.constEnd(); ++it) {
    const SongList album_songs = collection_backend_->GetAlbumSongs(it.key().first, it.key().second);
    for (const Song &album_song : album_songs) {
      if (it.value().contains(std::max(0, album_song.disc()))) continue;
      for (const QUrl &url : {album_song.art_automatic(), album_song.art_manual()}) {
        if (!cover_urls.contains(url) || filenames.contains(url.toLocalFile())) continue;
        filenames << url.toLocalFile();
      }
    }
  }

  return filenames;

}

// Returns the covers in the cache which would be found for the songs again when their cover is deleted, like a cover which was replaced by an embedded cover, the songs don't have the path of it anymore.
// The URLs are the files the cover is deleted for, or empty for all the songs of the disc, a cover still used by the other songs, like copies in another file type, is not returned.
// The songs are read from the collection, since the song can be an album from the album cover manager, which doesn't have the artists of a compilation.
QList<QUrl> AlbumCoverChoiceController::ReplacedCoversInCache(const Song &song, const QList<QUrl> &urls) const {

  SongList songs = SongList() << song;
  if (song.source() == Song::Source::Collection && !song.album().isEmpty()) {
    songs << collection_backend_->GetAlbumDiscSongs(song.collection_albumartist(), song.album(), song.disc());
  }

  QList<QUrl> cover_urls;
  QSet<QUrl> used_cover_urls;
  for (const Song &album_song : std::as_const(songs)) {
    if (!urls.isEmpty() && !urls.contains(album_song.url())) {
      used_cover_urls << album_song.art_manual();
      continue;
    }
    if (album_song.effective_albumartist().isEmpty() || album_song.effective_album().isEmpty()) continue;
    // The covers of compilations can also have been saved without the album artist before.
    QStringList albumartists = QStringList() << album_song.cover_albumartist();
    if (album_song.is_compilation() && !album_song.album().isEmpty()) albumartists << QString();
    for (const QString &albumartist : std::as_const(albumartists)) {
      const QUrl cover_url = QUrl::fromLocalFile(Song::ImageCacheDir(album_song.source()) + u'/' + QString::fromLatin1(CoverUtils::Sha1CoverHash(albumartist, album_song.effective_album(), album_song.disc()).toHex()) + u".jpg"_s);
      if (!cover_urls.contains(cover_url)) cover_urls << cover_url;
    }
  }
  cover_urls.removeIf([&used_cover_urls](const QUrl &cover_url) { return used_cover_urls.contains(cover_url); });

  return cover_urls;

}

// Returns true when the cover file is in the album cover cache directory, or the user confirmed deleting it and it's unchanged since.
bool AlbumCoverChoiceController::CanDeleteCoverFile(const Song::Source source, const QString &filename, const ConfirmedCoverFiles &confirmed_files) {

  // The cache is checked first, since checking the confirmed files reads the file.
  return IsInCoverCache(source, filename) || confirmed_files.contains(filename);

}

bool AlbumCoverChoiceController::DeleteCoverFile(const Song::Source source, const QUrl &url, const ConfirmedCoverFiles &confirmed_files) {

  if (!url.isValid() || !url.isLocalFile()) return true;

  const QString filename = url.toLocalFile();
  // The file is kept for the other discs using it, only the cover of this disc is cleared.
  if (confirmed_files.is_shared(filename)) return true;

  QFile file(filename);
  if (!file.exists()) return true;

  // The file can still change after DeleteCover() checked it, then it's kept, and the cover is not cleared.
  if (!CanDeleteCoverFile(source, filename, confirmed_files)) {
    qLog(Warning) << "Not deleting cover file" << filename << "which the user did not confirm deleting, or which changed since";
    return false;
  }

  if (!file.remove()) {
    qLog(Error) << "Failed to delete cover file" << filename << file.errorString();
    Q_EMIT Error(tr("Failed to delete cover file %1: %2").arg(filename, file.errorString()));
    return false;
  }

  return true;

}

// Returns true when all of the cover files of the songs can be deleted, shows an error when a cover file changed since the user confirmed deleting it.
// Songs can share a cover file, so the covers of all songs are checked before deleting any of them, then none of them are deleted when one of the files changed.
bool AlbumCoverChoiceController::CanDeleteCovers(const SongList &songs, const ConfirmedCoverFiles &confirmed_files) {

  QList<std::pair<Song, ConfirmedCoverFiles>> songs_confirmed_files;
  songs_confirmed_files.reserve(songs.count());
  for (const Song &song : songs) {
    songs_confirmed_files << std::make_pair(song, confirmed_files);
  }

  return CanDeleteCovers(songs_confirmed_files);

}

// The same for songs with the cover files the user confirmed deleting for each of them, like the songs of the tag editor, where the cover of each song can be deleted separately.
// Each cover file is only read once, also when many songs share it.
bool AlbumCoverChoiceController::CanDeleteCovers(const QList<std::pair<Song, ConfirmedCoverFiles>> &songs) {

  // A cover file which changed since the user confirmed deleting it is another cover, like a cover saved to the same file while the user was asked.
  // The hash of the content of each file is only computed once, songs can share a large cover file.
  QHash<QString, QByteArray> content_hashes;
  for (const std::pair<Song, ConfirmedCoverFiles> &song_confirmed_files : songs) {
    const Song &song = song_confirmed_files.first;
    for (const QUrl &url : {song.art_automatic(), song.art_manual()}) {
      if (!url.isValid() || !url.isLocalFile()) continue;
      const QString filename = url.toLocalFile();
      if (song_confirmed_files.second.is_shared(filename) || !QFile::exists(filename) || IsInCoverCache(song.source(), filename)) continue;
      if (!content_hashes.contains(filename)) {
        content_hashes.insert(filename, ConfirmedCoverFiles::ContentHash(filename));
      }
      if (!song_confirmed_files.second.contains(filename, content_hashes.value(filename))) {
        qLog(Warning) << "Not deleting the cover, the cover file" << filename << "was not confirmed for deleting, or it changed since";
        Q_EMIT Error(tr("The cover was not deleted, the cover file %1 changed since you confirmed deleting it.").arg(filename));
        return false;
      }
    }
  }

  return true;

}

// Asks the user to confirm deleting the cover files of the songs outside the album cover cache directory.
// Cover files also used by other discs of the album are not deleted, unless the covers of those discs are deleted too, with these songs or the other songs.
// Returns the files the user confirmed deleting, which can be none, or nothing when the user canceled.
std::optional<ConfirmedCoverFiles> AlbumCoverChoiceController::ConfirmDeleteCover(const SongList &songs, const SongList &other_deleted_songs) {

  const QStringList shared_filenames = CoverFilesOfOtherDiscs(songs + other_deleted_songs);
  QStringList filenames = CoverFilesOutsideCache(songs);
  filenames.removeIf([&shared_filenames](const QString &filename) { return shared_filenames.contains(filename); });
  // The files are recorded before asking, so a file changed while the user is asked is not deleted.
  const ConfirmedCoverFiles confirmed_files(filenames, shared_filenames);
  if (!filenames.isEmpty() && DeleteConfirmationDialog::warning(filenames, this) != QDialogButtonBox::Yes) {
    return std::nullopt;
  }

  return confirmed_files;

}

void AlbumCoverChoiceController::ShowCover(const Song &song, const QImage &image) {

  if (!image.isNull()) {
    QPixmap pixmap = QPixmap::fromImage(image);
    if (!pixmap.isNull()) {
      pixmap.setDevicePixelRatio(devicePixelRatioF());
      ShowCover(song, pixmap);
      return;
    }
  }

  for (const AlbumCoverLoaderOptions::Type type : std::as_const(cover_types_)) {
    switch (type) {
      case AlbumCoverLoaderOptions::Type::Unset:{
        if (song.art_unset()) {
          return;
        }
        break;
      }
      case AlbumCoverLoaderOptions::Type::Manual:{
        QPixmap pixmap;
        if (song.art_manual_is_valid() && song.art_manual().isLocalFile() && pixmap.load(song.art_manual().toLocalFile())) {
          pixmap.setDevicePixelRatio(devicePixelRatioF());
          ShowCover(song, pixmap);
          return;
        }
        break;
      }
      case AlbumCoverLoaderOptions::Type::Embedded:{
        if (song.art_embedded() && !song.url().isEmpty() && song.url().isValid() && song.url().isLocalFile()) {
          QImage image_embedded_cover;
          const TaggerResult result = tagger_client_->LoadCoverImageBlocking(song.url().toLocalFile(), image_embedded_cover);
          if (result.success() && !image_embedded_cover.isNull()) {
            QPixmap pixmap = QPixmap::fromImage(image_embedded_cover);
            if (!pixmap.isNull()) {
              pixmap.setDevicePixelRatio(devicePixelRatioF());
              ShowCover(song, pixmap);
              return;
            }
          }
        }
        break;
      }
      case AlbumCoverLoaderOptions::Type::Automatic:{
        QPixmap pixmap;
        if (song.art_automatic_is_valid() && song.art_automatic().isLocalFile() && pixmap.load(song.art_automatic().toLocalFile())) {
          pixmap.setDevicePixelRatio(devicePixelRatioF());
          ShowCover(song, pixmap);
          return;
        }
        break;
      }
    }
  }

}

void AlbumCoverChoiceController::ShowCover(const Song &song, const QPixmap &pixmap) {

  QDialog *dialog = new QDialog(this);
  dialog->setAttribute(Qt::WA_DeleteOnClose, true);

  // Use Artist - Album as the window title
  QString title_text(song.effective_albumartist());
  if (!song.effective_album().isEmpty()) title_text += " - "_L1 + song.effective_album();

  QLabel *label = new QLabel(dialog);
  label->setPixmap(pixmap);

  // Add (WxHpx) to the title before possibly resizing
  title_text += QLatin1String(" (") + QString::number(pixmap.width()) + QLatin1Char('x') + QString::number(pixmap.height()) + "px)"_L1;

  // Scale the cover down if it's larger than the screen in any direction, with some space for the title bar, taskbar etc.
  // The size of the cover is in device pixels, so the size of the screen is converted to device pixels too.
  const QSize screen_size = screen()->availableGeometry().size();
  const QSize max_size(static_cast<int>(screen_size.width() * 0.95 * pixmap.devicePixelRatioF()), static_cast<int>(screen_size.height() * 0.85 * pixmap.devicePixelRatioF()));
  if (pixmap.width() > max_size.width() || pixmap.height() > max_size.height()) {
    label->setPixmap(pixmap.scaled(max_size, Qt::KeepAspectRatio, Qt::SmoothTransformation));
  }

  dialog->setWindowTitle(title_text);
  dialog->setFixedSize(label->pixmap().size() / pixmap.devicePixelRatioF());
  dialog->show();

}

quint64 AlbumCoverChoiceController::SearchCoverAutomatically(const Song &song) {

  // Two searches for the same album would both save the cover, the second one with another filename, since the cover is not overwritten.
  // Songs without an album are searched for by the title, so only songs with the same title share the search.
  for (QMap<quint64, SongList>::iterator it = cover_fetching_tasks_.begin(); it != cover_fetching_tasks_.end(); ++it) {
    const Song &searched_song = it.value().first();
    if (searched_song.source() == song.source() && searched_song.collection_albumartist() == song.collection_albumartist() && searched_song.album() == song.album() && (!song.album().isEmpty() || searched_song.title() == song.title())) {
      it.value() << song;
      return it.key();
    }
  }

  const quint64 id = cover_fetcher_->FetchAlbumCover(song.cover_albumartist(), song.album(), song.title(), true);

  cover_fetching_tasks_.insert(id, SongList() << song);

  return id;

}

// Returns true when the song has a cover, or the cover was unset, then no cover is searched for automatically.
bool AlbumCoverChoiceController::HasCoverOrIsUnset(const Song &song) {
  return song.art_unset() || song.has_valid_art();
}

// Returns true when the cover of the song was changed since the automatic search was started, like when the user chose or unset the cover.
// The cover can also be changed for the album in the collection, like from the album cover manager, then that cover is shown for the current song.
bool AlbumCoverChoiceController::CoverChangedWhileSearching(const Song &song) {

  const Song current_song = current_albumcover_loader_->last_song();
  const bool is_current_song = song == current_song;
  if (is_current_song && HasCoverOrIsUnset(current_song)) return true;

  if (song.source() != Song::Source::Collection || !song.is_valid() || song.id() == -1) return false;

  const Song collection_song = collection_backend_->GetSongById(song.id());
  if (!collection_song.is_valid() || collection_song != song || !HasCoverOrIsUnset(collection_song)) return false;

  if (is_current_song) {
    Song changed_song = current_song;
    changed_song.set_art_unset(collection_song.art_unset());
    changed_song.set_art_embedded(collection_song.art_embedded());
    changed_song.set_art_automatic(collection_song.art_automatic());
    changed_song.set_art_manual(collection_song.art_manual());
    current_albumcover_loader_->LoadAlbumCover(changed_song);
  }

  return true;

}

void AlbumCoverChoiceController::AlbumCoverFetched(const quint64 id, const AlbumCoverImageResult &result, const CoverSearchStatistics &statistics) {

  Q_UNUSED(statistics);

  const SongList searched_songs = cover_fetching_tasks_.take(id);

  if (result.is_valid()) {
    // All the songs are checked before saving the cover, since saving it for one song changes the cover of the other songs of the album.
    SongList songs;
    for (const Song &song : searched_songs) {
      if (!CoverChangedWhileSearching(song)) songs << song;
    }
    // The cover is saved once for each destination, and set for the other songs with the same destination, songs of the album in another directory get their own cover file when the cover is saved in the album directory.
    // The cover of collection songs is embedded in all files of the disc at once, the cover of other songs, and of songs without an album, is embedded in each file.
    QMap<QString, QUrl> cover_urls;
    QSet<QUrl> embedded_urls;
    QSet<int> collection_embedded_discs;
    for (Song &song : songs) {
      if (get_save_album_cover_type() == CoverOptions::CoverType::Embedded && song.save_embedded_cover_supported()) {
        const bool collection_album = song.source() == Song::Source::Collection && !song.album().isEmpty();
        if (collection_album ? collection_embedded_discs.contains(std::max(0, song.disc())) : embedded_urls.contains(song.url())) continue;
        if (collection_album) {
          collection_embedded_discs.insert(std::max(0, song.disc()));
        }
        else {
          embedded_urls.insert(song.url());
        }
        SaveCoverEmbeddedToCollectionSongs(song, result);
        continue;
      }
      const QString cover_filepath = CoverFilePath(song, result.cover_url);
      if (!cover_urls.contains(cover_filepath)) {
        cover_urls.insert(cover_filepath, SaveCoverToFileAutomatic(song, result));
      }
      const QUrl cover_url = cover_urls.value(cover_filepath);
      if (!cover_url.isEmpty()) SaveArtManualToSong(song, cover_url);
    }
  }

  Q_EMIT AutomaticCoverSearchDone();

}

// Sets whether the song has an embedded cover, a new embedded cover replaces the manual cover of the song.
void AlbumCoverChoiceController::SaveArtEmbeddedToSong(Song &song, const bool art_embedded, const QList<QUrl> &urls) {

  if (!song.is_valid()) return;

  song.set_art_embedded(art_embedded);
  // Removing the embedded cover when the cover is unset should not reset art_unset.
  if (art_embedded) {
    song.clear_art_manual();
    song.set_art_unset(false);
  }

  if (song.source() == Song::Source::Collection) {
    // With the URLs of the files the cover was saved to, only the songs in those files are updated, instead of all the songs of the album.
    if (urls.isEmpty()) {
      collection_backend_->UpdateEmbeddedAlbumArtAsync(song.collection_albumartist(), song.album(), song.disc(), art_embedded);
    }
    else {
      collection_backend_->UpdateEmbeddedAlbumArtByUrlsAsync(urls, art_embedded);
    }
  }

  // The current song can be another song in the files the cover was saved to.
  // Only the embedded cover of the current song is changed, the song here was copied before the cover was saved, so its other cover state can be outdated, like when the cover was unset since then.
  Song current_song = current_albumcover_loader_->last_song();
  if (song != current_song && (song.source() != Song::Source::Collection || !current_song.is_valid() || current_song.source() != song.source() || !urls.contains(current_song.url()))) return;
  // The cover is already reloaded when it was deleted.
  if (!art_embedded && !current_song.art_embedded()) return;
  current_song.set_art_embedded(art_embedded);
  if (art_embedded) {
    current_song.clear_art_manual();
    current_song.set_art_unset(false);
  }
  current_albumcover_loader_->LoadAlbumCover(current_song);

}

// Songs without an album are not songs of the same album, so only the song is updated then.
void AlbumCoverChoiceController::UpdateManualArt(const SharedPtr<CollectionBackend> collection_backend, const Song &song, const QUrl &art_manual) {

  if (song.album().isEmpty()) {
    collection_backend->UpdateManualSongArtAsync(song.url(), song.beginning_nanosec(), art_manual);
  }
  else {
    collection_backend->UpdateManualAlbumArtAsync(song.collection_albumartist(), song.album(), song.disc(), art_manual);
  }

}

void AlbumCoverChoiceController::SaveArtManualToSong(Song &song, const QUrl &art_manual) {

  if (!song.is_valid()) return;

  song.set_art_manual(art_manual);
  song.set_art_unset(false);

  // Update the backends.
  switch (song.source()) {
    case Song::Source::Collection:
      UpdateManualArt(collection_backend_, song, art_manual);
      break;
    case Song::Source::LocalFile:
    case Song::Source::CDDA:
    case Song::Source::Device:
    case Song::Source::Stream:
    case Song::Source::RadioParadise:
    case Song::Source::SomaFM:
    case Song::Source::RadioBrowser:
    case Song::Source::Unknown:
      break;
    case Song::Source::Subsonic:
    case Song::Source::Plex:
    case Song::Source::Tidal:
    case Song::Source::Spotify:
    case Song::Source::Qobuz:
    case Song::Source::Jellyfin:
      StreamingServicePtr service = streaming_services_->ServiceBySource(song.source());
      if (!service) break;
      if (service->artists_collection_backend()) {
        UpdateManualArt(service->artists_collection_backend(), song, art_manual);
      }
      if (service->albums_collection_backend()) {
        UpdateManualArt(service->albums_collection_backend(), song, art_manual);
      }
      if (service->songs_collection_backend()) {
        UpdateManualArt(service->songs_collection_backend(), song, art_manual);
      }
      break;
  }

  if (IsCoverOfCurrentSong(song)) {
    Song current_song = current_albumcover_loader_->last_song();
    current_song.set_art_manual(art_manual);
    current_song.set_art_unset(false);
    current_albumcover_loader_->LoadAlbumCover(current_song);
  }

}

void AlbumCoverChoiceController::ClearAlbumCoverForSong(Song &song) {

  if (!song.is_valid()) return;

  song.set_art_unset(false);
  song.set_art_embedded(false);
  song.clear_art_automatic();
  song.clear_art_manual();

  CoverRemoved(song);

  if (song.source() == Song::Source::Collection) {
    collection_backend_->ClearAlbumArtAsync(song.collection_albumartist(), song.album(), song.disc(), false);
  }

  LoadCurrentAlbumCover(song);

}

void AlbumCoverChoiceController::ClearDeletedAlbumCover(Song &song, const QList<QUrl> &urls, const QList<QUrl> &art_urls) {

  song.set_art_unset(false);
  song.set_art_embedded(false);
  song.clear_art_automatic();
  song.clear_art_manual();

  // The cover is only deleted for these files, the album in another file type keeps its embedded cover.
  const quint64 id = NextCoverSaveId();
  for (const QUrl &url : urls) {
    removed_covers_.insert(FileCoverKey(song.source(), url), id);
  }

  collection_backend_->ClearDeletedAlbumArtAsync(song.collection_albumartist(), song.album(), song.disc(), urls, art_urls);

  // The current song can be another song of the album, also in another file type, then it only loses the deleted cover files.
  Song current_song = current_albumcover_loader_->last_song();
  if (!current_song.is_valid() || current_song.source() != Song::Source::Collection) return;
  if (!urls.contains(current_song.url()) && (current_song.album() != song.album() || !current_song.IsOnSameDisc(song))) return;
  if (CollectionBackend::ClearDeletedArt(current_song, urls, art_urls)) {
    current_albumcover_loader_->LoadAlbumCover(current_song);
  }

}

void AlbumCoverChoiceController::UnsetAlbumCoverForSong(Song &song) {

  if (!song.is_valid()) return;

  song.set_art_unset(true);
  song.set_art_embedded(false);
  song.clear_art_manual();
  song.clear_art_automatic();

  CoverRemoved(song);

  if (song.source() == Song::Source::Collection) {
    collection_backend_->UnsetAlbumArtAsync(song.collection_albumartist(), song.album(), song.disc());
  }

  LoadCurrentAlbumCover(song);

}

// Returns a higher ID each time, for a cover being embedded or removed, so the order of them is known.
quint64 AlbumCoverChoiceController::NextCoverSaveId() {
  return ++last_cover_save_id_;
}

QString AlbumCoverChoiceController::FileCoverKey(const Song::Source source, const QUrl &url) {
  return QString::number(static_cast<int>(source)) + QChar(u'\0') + url.toString(QUrl::FullyEncoded);
}

// Returns the same key for all the songs the cover is removed from in the collection, the parts are separated by a null character, which can't be in the tags.
// The cover of other songs, and of songs without an album, is only removed for the file.
QString AlbumCoverChoiceController::AlbumCoverKey(const Song &song) {

  if (song.source() != Song::Source::Collection || song.album().isEmpty()) return FileCoverKey(song.source(), song.url());

  return song.collection_albumartist() + QChar(u'\0') + song.album() + QChar(u'\0') + QString::number(std::max(0, song.disc()));

}

void AlbumCoverChoiceController::CoverRemoved(const Song &song) {
  removed_covers_.insert(AlbumCoverKey(song), NextCoverSaveId());
}

// Returns true when the cover was unset, cleared or deleted after saving the embedded cover was started.
// The files are written in the background, so the cover can be removed before they are written, then the song should not get the embedded cover.
bool AlbumCoverChoiceController::CoverRemovedSinceSave(const Song &song, const quint64 cover_save_id) const {
  return removed_covers_.value(AlbumCoverKey(song)) > cover_save_id || removed_covers_.value(FileCoverKey(song.source(), song.url())) > cover_save_id;
}

// Returns true when changing the cover of the song also changes the cover of the current song.
// The cover is changed for the whole disc in the collection, so the current song can be another song from the disc, like when the cover is changed from the album cover manager.
// Compilations are listed without an album artist in the album cover manager, the collection finds the songs by the album then.
bool AlbumCoverChoiceController::IsCoverOfCurrentSong(const Song &song) const {

  const Song &current_song = current_albumcover_loader_->last_song();
  if (song == current_song) return true;

  if (song.source() != Song::Source::Collection || !current_song.is_valid() || current_song.source() != song.source()) return false;
  if (song.album().isEmpty() || current_song.album() != song.album() || !current_song.IsOnSameDisc(song)) return false;

  return current_song.collection_albumartist() == song.collection_albumartist();

}

// Only the cover of the current song is changed, the song can be an album from the album cover manager, which doesn't have the metadata of the current song.
void AlbumCoverChoiceController::LoadCurrentAlbumCover(const Song &song) {

  if (!IsCoverOfCurrentSong(song)) return;

  Song current_song = current_albumcover_loader_->last_song();
  current_song.set_art_unset(song.art_unset());
  current_song.set_art_embedded(song.art_embedded());
  current_song.set_art_automatic(song.art_automatic());
  current_song.set_art_manual(song.art_manual());
  current_albumcover_loader_->LoadAlbumCover(current_song);

}

// Returns the file SaveCoverToFileAutomatic() saves the cover of the song to, unless the file exists and is not overwritten.
// The artist of the song is not used for compilations, the file could be the cover of an album by that artist with the same name.
QString AlbumCoverChoiceController::CoverFilePath(const Song &song, const QUrl &cover_url) const {

  return CoverUtils::CoverFilePath(cover_options_, song.source(), song.cover_albumartist(), song.effective_album(), song.disc(), song.album_id(), QFileInfo(song.url().toLocalFile()).path(), cover_url, u"jpg"_s);

}

QUrl AlbumCoverChoiceController::SaveCoverToFileAutomatic(const Song &song, const AlbumCoverImageResult &result, const bool force_overwrite) {

  return SaveCoverToFileAutomatic(song.source(),
                                  song.cover_albumartist(),
                                  song.effective_album(),
                                  song.disc(),
                                  song.album_id(),
                                  QFileInfo(song.url().toLocalFile()).path(),
                                  result,
                                  force_overwrite);

}

QUrl AlbumCoverChoiceController::SaveCoverToFileAutomatic(const Song::Source source,
                                                          const QString &artist,
                                                          const QString &album,
                                                          const int disc,
                                                          const QString &album_id,
                                                          const QString &album_dir,
                                                          const AlbumCoverImageResult &result,
                                                          const bool force_overwrite) {

  QString filepath = CoverUtils::CoverFilePath(cover_options_, source, artist, album, disc, album_id, album_dir, result.cover_url, u"jpg"_s);
  if (filepath.isEmpty()) return QUrl();

  // The cover is always saved as JPEG.
  QByteArray image_data = result.image_data;
  if (!result.is_jpeg()) {
    image_data = ImageUtils::SaveImageToJpegData(result.image.isNull() ? QImage::fromData(result.image_data) : result.image, ImageUtils::kCoverJpegQuality);
    if (image_data.isEmpty()) {
      qLog(Error) << "Failed writing cover to file" << filepath;
      Q_EMIT Error(tr("Failed writing cover to file %1.").arg(filepath));
      return QUrl();
    }
  }

  QFile file(filepath);
  // Don't overwrite when saving in album dir if the filename is set to pattern unless "force_overwrite" is set.
  // The cover type from the settings decides the path, also when the tag editor embeds the cover, then the songs which don't support it still get a cover file in the album dir.
  if (source == Song::Source::Collection && !cover_options_.cover_overwrite && !force_overwrite && cover_options_.cover_type == CoverOptions::CoverType::Album && cover_options_.cover_filename == CoverOptions::CoverFilename::Pattern && file.exists()) {
    while (file.exists()) {
      // The same cover is already saved, like for another disc in the same directory.
      if (Utilities::ReadDataFromFile(file.fileName()) == image_data) {
        return QUrl::fromLocalFile(file.fileName());
      }
      QFileInfo fileinfo(file.fileName());
      file.setFileName(fileinfo.path() + "/0"_L1 + fileinfo.fileName());
    }
    filepath = file.fileName();
  }

  if (!SaveCoverDataToFile(filepath, image_data)) return QUrl();

  return QUrl::fromLocalFile(filepath);

}

void AlbumCoverChoiceController::SaveCoverEmbeddedToCollectionSongs(const Song &song, const AlbumCoverImageResult &result) {

  // Empty cover data removes the embedded cover, so a result with only an image, like an image dropped on the cover, is encoded first, otherwise the existing embedded covers would be removed instead.
  if (result.image_data.isEmpty() && !result.image.isNull()) {
    const QByteArray image_data = ImageUtils::SaveImageToJpegData(result.image, ImageUtils::kCoverJpegQuality);
    if (image_data.isEmpty()) {
      qLog(Error) << "Could not encode the cover image for" << song.url();
      return;
    }
    SaveCoverEmbeddedToCollectionSongs(song, QString(), image_data, u"image/jpeg"_s);
    return;
  }

  SaveCoverEmbeddedToCollectionSongs(song, QString(), result.image_data, result.mime_type);

}

// The cover is only embedded in the file of the song when it has no album, the title is not used as the album, since that can be the name of another album.
void AlbumCoverChoiceController::SaveCoverEmbeddedToCollectionSongs(const Song &song, const QString &cover_filename, const QByteArray &image_data, const QString &mime_type) {

  if (song.source() == Song::Source::Collection && !song.album().isEmpty()) {
    SaveCoverEmbeddedToCollectionSongs(song.collection_albumartist(), song.album(), song.disc(), cover_filename, image_data, mime_type);
  }
  else {
    SaveCoverEmbeddedToSong(song, cover_filename, image_data, mime_type);
  }

}

// The cover can't be embedded in all the songs of the disc, like copies in another file type or from a CUE sheet, they get a cover file instead, like in the album cover manager.
// Without a cover, the embedded covers are removed, then nothing is done for these songs.
// The songs are read in a single thread, so the covers are saved in the order they were chosen, otherwise an older cover can replace a newer one.
void AlbumCoverChoiceController::SaveCoverEmbeddedToCollectionSongs(const QString &effective_albumartist, const QString &effective_album, const int disc, const QString &cover_filename, const QByteArray &image_data, const QString &mime_type) {

  // The cover can be removed while the songs are read.
  const quint64 cover_save_id = NextCoverSaveId();

  QFuture<SongList> future = QtConcurrent::run(cover_save_thread_pool_, [collection_backend = collection_backend_, effective_albumartist, effective_album, disc]() {
    const SongList songs = collection_backend->GetAlbumDiscSongs(effective_albumartist, effective_album, disc);
    // This is done in a concurrent thread so close the unique DB connection.
    collection_backend->Close();
    return songs;
  });
  QFutureWatcher<SongList> *watcher = new QFutureWatcher<SongList>(this);
  QObject::connect(watcher, &QFutureWatcher<SongList>::finished, this, [this, watcher, cover_filename, image_data, mime_type, cover_save_id]() {
    const SongList collection_songs = watcher->result();
    watcher->deleteLater();
    SongList songs_not_supported;
    QSet<QUrl> embedded_urls;
    for (const Song &collection_song : collection_songs) {
      if (!collection_song.save_embedded_cover_supported()) {
        if (!CoverRemovedSinceSave(collection_song, cover_save_id)) songs_not_supported << collection_song;
        continue;
      }
      if (embedded_urls.contains(collection_song.url())) continue;
      embedded_urls.insert(collection_song.url());
      SaveCoverEmbeddedToSong(collection_song, cover_filename, image_data, mime_type, cover_save_id);
    }
    if (!cover_filename.isEmpty() || !image_data.isEmpty()) {
      SaveCoverFileToCollectionSongs(songs_not_supported, cover_filename, image_data, mime_type);
    }
  });
  watcher->setFuture(future);

}

// Sets the cover file only for these songs, the other songs of the disc have the cover embedded.
// An embedded cover already in the files can't be replaced, so it's no longer used, without changing the files.
void AlbumCoverChoiceController::SaveCoverFileToCollectionSongs(const SongList &songs, const QString &cover_filename, const QByteArray &image_data, const QString &mime_type) {

  const AlbumCoverImageResult result(QUrl(), mime_type, image_data);
  const Song current_song = current_albumcover_loader_->last_song();
  QMap<QString, QUrl> cover_urls;
  QList<QUrl> embedded_urls;
  for (const Song &song : songs) {
    QUrl cover_url;
    if (cover_filename.isEmpty()) {
      const QString cover_filepath = CoverFilePath(song, QUrl());
      if (!cover_urls.contains(cover_filepath)) {
        cover_urls.insert(cover_filepath, SaveCoverToFileAutomatic(song, result));
      }
      cover_url = cover_urls.value(cover_filepath);
    }
    else {
      cover_url = QUrl::fromLocalFile(cover_filename);
    }
    // Saving the cover failed, keep the existing cover.
    if (cover_url.isEmpty()) continue;

    if (song.art_embedded() && !embedded_urls.contains(song.url())) embedded_urls << song.url();
    collection_backend_->UpdateManualSongArtAsync(song.url(), song.beginning_nanosec(), cover_url);

    if (song == current_song) {
      Song changed_song = current_song;
      changed_song.set_art_embedded(false);
      changed_song.set_art_manual(cover_url);
      changed_song.set_art_unset(false);
      current_albumcover_loader_->LoadAlbumCover(changed_song);
    }
  }

  if (!embedded_urls.isEmpty()) {
    collection_backend_->UpdateEmbeddedAlbumArtByUrlsAsync(embedded_urls, false);
  }

}

void AlbumCoverChoiceController::SaveCoverEmbeddedToSong(const Song &song, const QString &cover_filename, const QByteArray &image_data, const QString &mime_type) {
  SaveCoverEmbeddedToSong(song, cover_filename, image_data, mime_type, NextCoverSaveId());
}

void AlbumCoverChoiceController::SaveCoverEmbeddedToSong(const Song &song, const QString &cover_filename, const QByteArray &image_data, const QString &mime_type, const quint64 cover_save_id) {

  QMutexLocker l(&mutex_cover_save_tasks_);
  cover_save_tasks_.append(song);
  const bool art_embedded = !cover_filename.isEmpty() || !image_data.isEmpty();
  TaggerReplyPtr reply = tagger_client_->SaveCoverAsync(song.url().toLocalFile(), SaveTagCoverData(cover_filename, image_data, mime_type));
  SharedPtr<QMetaObject::Connection> connection = make_shared<QMetaObject::Connection>();
  *connection = QObject::connect(&*reply, &TaggerReply::Finished, this, [this, reply, song, art_embedded, cover_save_id, connection]() {
    SaveEmbeddedCoverFinished(reply, song, art_embedded, cover_save_id);
    QObject::disconnect(*connection);
  });

}

// WebP needs an image format plugin, which can be missing.
bool AlbumCoverChoiceController::IsKnownImageExtension(const QString &suffix) {

  static const QSet<QString> extensions = {u"png"_s, u"jpg"_s, u"jpeg"_s, u"bmp"_s, u"gif"_s, u"xpm"_s, u"pbm"_s, u"pgm"_s, u"ppm"_s, u"xbm"_s};

  return extensions.contains(suffix) || (suffix == "webp"_L1 && QImageReader::supportedImageFormats().contains("webp"));

}

bool AlbumCoverChoiceController::CanAcceptDrag(const QDragEnterEvent *e) {

  const QList<QUrl> urls = e->mimeData()->urls();
  for (const QUrl &url : urls) {
    const QString suffix = QFileInfo(url.toLocalFile()).suffix().toLower();
    if (IsKnownImageExtension(suffix)) return true;
  }
  return e->mimeData()->hasImage();

}

// Saves the cover that the user picked through a drag and drop operation.
// A file which is not a valid image is not used, the existing cover is kept, and an error is shown.
void AlbumCoverChoiceController::SaveCover(Song &song, const QDropEvent *e) {

  const QList<QUrl> urls = e->mimeData()->urls();
  for (const QUrl &url : urls) {

    const QString filename = url.toLocalFile();
    const QString suffix = QFileInfo(filename).suffix().toLower();

    if (IsKnownImageExtension(suffix)) {
      if (LoadImageFromFile(filename).image.isNull()) return;
      if (get_save_album_cover_type() == CoverOptions::CoverType::Embedded && song.save_embedded_cover_supported()) {
        SaveCoverEmbeddedToCollectionSongs(song, filename);
      }
      else {
        SaveArtManualToSong(song, url);
      }
      return;
    }
  }

  if (e->mimeData()->hasImage()) {
    QImage image = qvariant_cast<QImage>(e->mimeData()->imageData());
    if (!image.isNull()) {
      SaveCoverAutomatic(song, AlbumCoverImageResult(image));
    }
  }

}

// Saves the given image in album directory or cache as a cover for 'album artist' - 'album'. The method returns path of the image.
QUrl AlbumCoverChoiceController::SaveCoverAutomatic(Song &song, const AlbumCoverImageResult &result) {

  QUrl cover_url;
  switch (get_save_album_cover_type()) {
    case CoverOptions::CoverType::Embedded:{
      if (song.save_embedded_cover_supported()) {
        SaveCoverEmbeddedToCollectionSongs(song, result);
        break;
      }
      [[fallthrough]];
    }
    case CoverOptions::CoverType::Cache:
    case CoverOptions::CoverType::Album:{
      cover_url = SaveCoverToFileAutomatic(song, result);
      if (!cover_url.isEmpty()) SaveArtManualToSong(song, cover_url);
      break;
    }
  }

  return cover_url;

}

void AlbumCoverChoiceController::SaveEmbeddedCoverFinished(TaggerReplyPtr reply, Song song, const bool art_embedded, const quint64 cover_save_id) {

  std::optional<bool> last_art_embedded;
  {
    QMutexLocker l(&mutex_cover_save_tasks_);
    // Only remove this save, saves to the same song can overlap, like when removing a cover right after setting it.
    if (!cover_save_tasks_.removeOne(song)) return;
    // The covers are saved in order, so the last successful save decides whether the song has an embedded cover, it is applied when the last pending save to the song finished, also when that save failed.
    // When the cover was removed since, this result and the results of the saves before it are not used.
    if (CoverRemovedSinceSave(song, cover_save_id)) {
      cover_save_results_.remove(song);
    }
    else if (reply->success()) {
      cover_save_results_.insert(song, art_embedded);
    }
    if (!cover_save_tasks_.contains(song) && cover_save_results_.contains(song)) {
      last_art_embedded = cover_save_results_.take(song);
    }
  }

  if (!reply->success()) {
    Q_EMIT Error(tr("Could not save cover to file %1.").arg(song.url().toLocalFile()));
  }

  // Only the songs in the file of this song are updated, the cover is saved to each file of the album separately, and an album without an album artist also matches the compilations with the same album name.
  if (last_art_embedded.has_value()) {
    SaveArtEmbeddedToSong(song, last_art_embedded.value(), QList<QUrl>() << song.url());
  }

  Q_EMIT EmbeddedCoverSaved(song, reply->success());

}
