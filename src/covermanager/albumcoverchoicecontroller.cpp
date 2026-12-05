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

#include <utility>
#include <memory>
#include <atomic>
#include <optional>

#include <QtGlobal>
#include <QGuiApplication>
#include <QtConcurrentRun>
#include <QFuture>
#include <QFutureWatcher>
#include <QScreen>
#include <QWidget>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QSaveFile>
#include <QFileInfo>
#include <QMimeData>
#include <QSet>
#include <QHash>
#include <QMap>
#include <QList>
#include <QVariant>
#include <QString>
#include <QStringList>
#include <QRegularExpression>
#include <QUrl>
#include <QImage>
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
#include <QScopedValueRollback>
#include <QtEvents>

#include "constants/filenameconstants.h"
#include "constants/filefilterconstants.h"
#include "constants/coverssettings.h"
#include "utilities/strutils.h"
#include "utilities/mimeutils.h"
#include "utilities/coveroptions.h"
#include "utilities/coverutils.h"
#include "utilities/imageutils.h"
#include "utilities/screenutils.h"
#include "dialogs/deleteconfirmationdialog.h"
#include "core/logging.h"
#include "core/song.h"
#include "core/iconloader.h"
#include "core/settings.h"
#include "tagger/taggerclient.h"
#include "tagger/taggerfilelocks.h"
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
      saving_automatic_cover_(false),
      save_embedded_cover_override_(false) {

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

  Controllers() << this;

}

AlbumCoverChoiceController::~AlbumCoverChoiceController() {

  Controllers().removeAll(this);

}

QList<AlbumCoverChoiceController*> &AlbumCoverChoiceController::Controllers() {

  static QList<AlbumCoverChoiceController*> controllers;
  return controllers;

}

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

AlbumCoverImageResult AlbumCoverChoiceController::LoadImageFromFile(Song *song) {

  if (!song->url().isValid() || !song->url().isLocalFile()) {
    return AlbumCoverImageResult();
  }

  QString cover_file = QFileDialog::getOpenFileName(this, tr("Load cover from disk"), GetInitialPathForFileDialog(*song, QString()), tr(kLoadImageFileFilter) + u";;"_s + tr(kAllFilesFilterSpec));
  if (cover_file.isEmpty()) return AlbumCoverImageResult();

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

  if (result.image.loadFromData(result.image_data)) {
    result.cover_url = QUrl::fromLocalFile(cover_file);
    result.mime_type = Utilities::MimeTypeFromData(result.image_data);
  }

  return result;

}

QUrl AlbumCoverChoiceController::LoadCoverFromFile(Song *song) {

  if (!song->url().isValid() || !song->url().isLocalFile() || song->effective_albumartist().isEmpty() || song->album().isEmpty()) return QUrl();

  QString cover_file = QFileDialog::getOpenFileName(this, tr("Load cover from disk"), GetInitialPathForFileDialog(*song, QString()), tr(kLoadImageFileFilter) + u";;"_s + tr(kAllFilesFilterSpec));
  if (cover_file.isEmpty() || QImage(cover_file).isNull()) return QUrl();

  switch (get_save_album_cover_type()) {
    case CoverOptions::CoverType::Embedded:
      if (song->save_embedded_cover_supported()) {
        SaveCoverEmbeddedToCollectionSongs(*song, cover_file);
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

void AlbumCoverChoiceController::SaveCoverToFileManual(const Song &song, const AlbumCoverImageResult &result) {

  QString initial_file_name = "/"_L1;

  if (!song.effective_albumartist().isEmpty()) {
    initial_file_name = initial_file_name + song.effective_albumartist();
  }
  initial_file_name = initial_file_name + QLatin1Char('-') + (song.effective_album().isEmpty() ? tr("unknown") : song.effective_album()) + ".jpg"_L1;
  initial_file_name = initial_file_name.toLower();
  static const QRegularExpression regex_whitespaces(u"\\s"_s);
  initial_file_name.replace(regex_whitespaces, u"-"_s);
  static const QRegularExpression regex_invalid_fat_characters(QLatin1String(kInvalidFatCharactersRegex), QRegularExpression::CaseInsensitiveOption);
  initial_file_name.remove(regex_invalid_fat_characters);

  QString save_filename = QFileDialog::getSaveFileName(this, tr("Save album cover"), GetInitialPathForFileDialog(song, initial_file_name), tr(kSaveImageFileFilter) + u";;"_s + tr(kAllFilesFilterSpec));

  if (save_filename.isEmpty()) return;

  SaveCoverToChosenFile(save_filename, result);

}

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
    QSaveFile file(save_filename);
    if (!file.open(QIODevice::WriteOnly)) {
      qLog(Error) << "Failed to open cover file" << save_filename << "for writing:" << file.errorString();
      Q_EMIT Error(tr("Failed to open cover file %1 for writing: %2").arg(save_filename, file.errorString()));
      return false;
    }
    // A short write is a failure too, QSaveFile discards the file if it is not committed, so an existing file is not left truncated.
    if (file.write(result.image_data) != result.image_data.size() || !file.commit()) {
      qLog(Error) << "Failed writing cover to file" << save_filename << file.errorString();
      Q_EMIT Error(tr("Failed writing cover to file %1: %2").arg(save_filename, file.errorString()));
      return false;
    }
    return true;
  }

  QImage image = result.image;
  if (image.isNull() && !result.image_data.isEmpty()) {
    image.loadFromData(result.image_data);
  }
  if (!image.save(save_filename, format.constData())) {
    qLog(Error) << "Failed writing cover to file" << save_filename;
    Q_EMIT Error(tr("Failed writing cover to file %1.").arg(save_filename));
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

void AlbumCoverChoiceController::LoadCoverFromURL(Song *song) {

  if (!song->url().isValid() || !song->url().isLocalFile() || song->effective_albumartist().isEmpty() || song->album().isEmpty()) return;

  const AlbumCoverImageResult result = LoadImageFromURL();
  if (!result.image.isNull()) {
    SaveCoverAutomatic(song, result);
  }

}

AlbumCoverImageResult AlbumCoverChoiceController::LoadImageFromURL() {

  if (!cover_from_url_dialog_) { cover_from_url_dialog_ = new CoverFromURLDialog(network_, this); }

  return cover_from_url_dialog_->Exec();

}

void AlbumCoverChoiceController::SearchForCover(Song *song) {

  if (!song->url().isValid() || !song->url().isLocalFile() || song->effective_albumartist().isEmpty() || song->album().isEmpty()) return;

  // Get something sensible to stick in the search box
  AlbumCoverImageResult result = SearchForImage(song);
  if (result.is_valid()) {
    SaveCoverAutomatic(song, result);
  }

}

AlbumCoverImageResult AlbumCoverChoiceController::SearchForImage(Song *song) {

  if (!song->url().isValid() || !song->url().isLocalFile() || song->effective_albumartist().isEmpty() || song->album().isEmpty()) return AlbumCoverImageResult();

  QString album = song->effective_album();
  album = Song::AlbumRemoveDiscMisc(album);

  // Get something sensible to stick in the search box
  return cover_searcher_->Exec(song->effective_albumartist(), album);

}

void AlbumCoverChoiceController::UnsetCover(Song *song) {

  if (!song->url().isValid() || !song->url().isLocalFile() || song->effective_albumartist().isEmpty() || song->album().isEmpty()) return;

  UnsetAlbumCoverForSong(song);

}

void AlbumCoverChoiceController::ClearCover(Song *song) {

  if (!song->url().isValid() || !song->url().isLocalFile() || song->effective_albumartist().isEmpty() || song->album().isEmpty()) return;

  ClearAlbumCoverForSong(song);

}

bool AlbumCoverChoiceController::DeleteCover(Song *song, const bool unset, const ConfirmedCoverFiles &confirmed_files) {

  if (!song->url().isValid() || !song->url().isLocalFile() || song->effective_albumartist().isEmpty() || song->album().isEmpty()) return false;

  if (!CanDeleteCovers(SongList() << *song, confirmed_files)) return false;

  if (song->art_embedded() && song->save_embedded_cover_supported()) {
    SaveCoverEmbeddedToCollectionSongs(*song, AlbumCoverImageResult());
  }

  bool success = true;

  if (DeleteCoverFile(song->source(), song->art_automatic(), confirmed_files)) {
    song->clear_art_automatic();
  }
  else {
    success = false;
  }

  if (DeleteCoverFile(song->source(), song->art_manual(), confirmed_files)) {
    song->clear_art_manual();
  }
  else {
    success = false;
  }

  if (success) {
    if (unset) UnsetCover(song);
    else ClearCover(song);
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

bool AlbumCoverChoiceController::CanDeleteCoverFile(const Song::Source source, const QString &filename, const ConfirmedCoverFiles &confirmed_files) {

  // The cache is checked first, since checking the confirmed files reads the file.
  return IsInCoverCache(source, filename) || confirmed_files.contains(filename);

}

bool AlbumCoverChoiceController::DeleteCoverFile(const Song::Source source, const QUrl &url, const ConfirmedCoverFiles &confirmed_files) {

  if (!url.isValid() || !url.isLocalFile()) return true;

  const QString filename = url.toLocalFile();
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

bool AlbumCoverChoiceController::CanDeleteCovers(const SongList &songs, const ConfirmedCoverFiles &confirmed_files) {

  QList<std::pair<Song, ConfirmedCoverFiles>> songs_confirmed_files;
  songs_confirmed_files.reserve(songs.count());
  for (const Song &song : songs) {
    songs_confirmed_files << std::make_pair(song, confirmed_files);
  }

  return CanDeleteCovers(songs_confirmed_files);

}

bool AlbumCoverChoiceController::CanDeleteCovers(const QList<std::pair<Song, ConfirmedCoverFiles>> &songs) {

  // A cover file which changed since the user confirmed deleting it is another cover, like a cover saved to the same file while the user was asked.
  // The hash of the content of each file is only computed once, songs can share a large cover file.
  QHash<QString, QByteArray> content_hashes;
  for (const std::pair<Song, ConfirmedCoverFiles> &song_confirmed_files : songs) {
    const Song &song = song_confirmed_files.first;
    for (const QUrl &url : {song.art_automatic(), song.art_manual()}) {
      if (!url.isValid() || !url.isLocalFile()) continue;
      const QString filename = url.toLocalFile();
      if (!QFile::exists(filename) || IsInCoverCache(song.source(), filename)) continue;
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

std::optional<ConfirmedCoverFiles> AlbumCoverChoiceController::ConfirmDeleteCover(const SongList &songs) {

  const QStringList filenames = CoverFilesOutsideCache(songs);
  // The files are recorded before asking, so a file changed while the user is asked is not deleted.
  const ConfirmedCoverFiles confirmed_files(filenames);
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

  // If the cover is larger than the screen, resize the window 85% seems to be enough to account for title bar and taskbar etc.
  QScreen *screen = Utilities::GetScreen(this);
  QRect screenGeometry = screen->availableGeometry();
  int desktop_height = screenGeometry.height();
  int desktop_width = screenGeometry.width();

  // Resize differently if monitor is in portrait mode
  if (desktop_width < desktop_height) {
    const int new_width = static_cast<int>(static_cast<double>(desktop_width) * 0.95);
    if (new_width < pixmap.width()) {
      label->setPixmap(pixmap.scaledToWidth(static_cast<int>(new_width * pixmap.devicePixelRatioF()), Qt::SmoothTransformation));
    }
  }
  else {
    const int new_height = static_cast<int>(static_cast<double>(desktop_height) * 0.85);
    if (new_height < pixmap.height()) {
      label->setPixmap(pixmap.scaledToHeight(static_cast<int>(new_height * pixmap.devicePixelRatioF()), Qt::SmoothTransformation));
    }
  }

  dialog->setWindowTitle(title_text);
  dialog->setFixedSize(label->pixmap(Qt::ReturnByValue).size() / pixmap.devicePixelRatioF());
  dialog->show();

}

quint64 AlbumCoverChoiceController::SearchCoverAutomatically(const Song &song) {

  // Two searches for the same album would both save the cover, the second one with another filename, since the cover is not overwritten.
  // Songs without an album are searched for by the title, so only songs with the same title share the search.
  for (QMap<quint64, SongList>::iterator it = cover_fetching_tasks_.begin(); it != cover_fetching_tasks_.end(); ++it) {
    if (IsSameAutomaticCoverSearch(it.value().first(), song)) {
      it.value() << song;
      return it.key();
    }
  }

  const quint64 id = cover_fetcher_->FetchAlbumCover(song.effective_albumartist(), song.album(), song.title(), true);

  cover_fetching_tasks_.insert(id, SongList() << song);
  // The result is saved like the cover was saved when the search started, also when the settings change while searching, the searches were stopped by the cover changes for that.
  cover_fetching_save_types_.insert(id, get_save_album_cover_type());

  return id;

}

bool AlbumCoverChoiceController::IsSameAutomaticCoverSearch(const Song &searched_song, const Song &song) {

  return searched_song.source() == song.source() && searched_song.effective_albumartist() == song.effective_albumartist() && searched_song.album() == song.album() && (!song.album().isEmpty() || searched_song.title() == song.title());

}

bool AlbumCoverChoiceController::CoverIsSavedForAlbum(const Song::Source source) {

  switch (source) {
    case Song::Source::Collection:
    case Song::Source::Subsonic:
    case Song::Source::Plex:
    case Song::Source::Tidal:
    case Song::Source::Spotify:
    case Song::Source::Qobuz:
    case Song::Source::Jellyfin:
      return true;
    case Song::Source::LocalFile:
    case Song::Source::CDDA:
    case Song::Source::Device:
    case Song::Source::Stream:
    case Song::Source::RadioParadise:
    case Song::Source::SomaFM:
    case Song::Source::RadioBrowser:
    case Song::Source::Unknown:
      break;
  }

  return false;

}

bool AlbumCoverChoiceController::IsSameCoverAlbum(const Song &searched_song, const Song &song) {

  if (searched_song.album() != song.album()) return false;

  // The cover saved for an album without an album artist is saved for the songs of the compilations of the album, and the cover saved for an album artist is saved for the songs of the compilations with that album artist, so the albums can share songs when one of them has no album artist.
  if (searched_song.effective_albumartist().isEmpty() || song.effective_albumartist().isEmpty()) return true;

  return searched_song.effective_albumartist() == song.effective_albumartist();

}

bool AlbumCoverChoiceController::IsSameFile(const QUrl &url1, const QUrl &url2) {

  if (url1.isEmpty() || url2.isEmpty()) return false;
  if (url1 == url2) return true;

  // The files are compared by their identity, like the tagger locks them, so also hard links are the same file.
  return url1.isLocalFile() && url2.isLocalFile() && TaggerFileLocks::IsSameFile(url1.toLocalFile(), url2.toLocalFile());

}

QString AlbumCoverChoiceController::CanonicalFilePath(const QString &filename) {

  const QString canonical_filepath = QFileInfo(filename).canonicalFilePath();
  return canonical_filepath.isEmpty() ? filename : canonical_filepath;

}

AlbumCoverChoiceController::CoverOverlap AlbumCoverChoiceController::AutomaticCoverOverlap(const Song &searched_song, const Song &song, const bool embedded) {

  // The same file, also when it's opened from another source, like a file of the collection opened from the files view, or through a symbolic link.
  const bool same_file = IsSameFile(searched_song.url(), song.url());

  if (CoverIsSavedForAlbum(searched_song.source())) {
    // The result is saved for all the songs of the album, so the search is stopped.
    if (same_file) return CoverOverlap::Search;
    if (IsSameCoverAlbum(searched_song, song)) {
      if (searched_song.source() == song.source()) return CoverOverlap::Search;
      // The result for the collection is embedded in all the files of the album, also the file of the song opened from the files view.
      if (searched_song.source() == Song::Source::Collection && song.source() == Song::Source::LocalFile && embedded) return CoverOverlap::Search;
    }
  }
  else {
    if (same_file) return CoverOverlap::SearchedSong;
    // The cover set for the album in the collection can be embedded in all the files of the album, also the file of the searched song opened from the files view.
    if (song.source() == Song::Source::Collection && searched_song.source() == Song::Source::LocalFile && embedded && IsSameCoverAlbum(searched_song, song)) return CoverOverlap::SearchedSong;
  }

  return CoverOverlap::None;

}

void AlbumCoverChoiceController::CancelAutomaticCoverSearch(const Song &song, const QUrl &cover_url) {

  // The search itself is not stopped, its result is not saved, and AutomaticCoverSearchDone is still emitted when it's finished.
  // The cover saved for the album, in the collection or the streaming service, is saved for all the songs of the album, so the search is stopped when the result would replace the cover set for the song for one of the songs of the search, a search can have songs of a compilation and other songs of the album, so all the songs are checked.
  // The cover of other songs, like files which are not in the collection, is only saved for the song, so only those songs are removed from the searches, the other songs of the search still get the result.
  // The results which are embedded in the collection songs of the album while the songs are looked up are not saved either.
  // Other albums can have the cover file set for the song, the cache file is the same for artists and albums which only differ in case, the cover file in the album directory can be the same for the albums in the directory, and the cover set for the song can be the cover file of another album, so the results of the other searches are not saved to that file.
  const QString cover_filepath = cover_url.isLocalFile() ? CanonicalFilePath(cover_url.toLocalFile()) : QString();
  for (AlbumCoverChoiceController *controller : std::as_const(Controllers())) {
    // The results being embedded are embedded also when the cover settings were changed since.
    for (const std::pair<Song, SharedPtr<std::atomic<bool>>> &automatic_embedded_cover : std::as_const(controller->automatic_embedded_covers_)) {
      if (AutomaticCoverOverlap(automatic_embedded_cover.first, song, true) != CoverOverlap::None) {
        automatic_embedded_cover.second->store(true);
      }
    }
    for (QMap<quint64, SongList>::iterator it = controller->cover_fetching_tasks_.begin(); it != controller->cover_fetching_tasks_.end();) {
      SongList &songs = it.value();
      const CoverOptions::CoverType save_type = controller->AutomaticCoverSaveType(it.key());
      if (std::any_of(songs.constBegin(), songs.constEnd(), [&song, save_type](const Song &searched_song) { return AutomaticCoverOverlap(searched_song, song, SavesAutomaticCoverEmbedded(searched_song, save_type)) == CoverOverlap::Search; })) {
        songs.clear();
      }
      else {
        songs.removeIf([&song, save_type](const Song &searched_song) { return AutomaticCoverOverlap(searched_song, song, SavesAutomaticCoverEmbedded(searched_song, save_type)) != CoverOverlap::None; });
      }
      if (songs.isEmpty()) {
        controller->cover_fetching_set_cover_files_.remove(it.key());
        controller->cover_fetching_save_types_.remove(it.key());
        it = controller->cover_fetching_tasks_.erase(it);
      }
      else {
        if (!cover_filepath.isEmpty()) controller->cover_fetching_set_cover_files_[it.key()] << cover_filepath;
        ++it;
      }
    }
  }

}

bool AlbumCoverChoiceController::SavesAutomaticCoverEmbedded(const Song &song) const {

  return SavesAutomaticCoverEmbedded(song, get_save_album_cover_type());

}

bool AlbumCoverChoiceController::SavesAutomaticCoverEmbedded(const Song &song, const CoverOptions::CoverType save_type) {

  return save_type == CoverOptions::CoverType::Embedded && song.save_embedded_cover_supported();

}

CoverOptions::CoverType AlbumCoverChoiceController::AutomaticCoverSaveType(const quint64 id) const {

  return cover_fetching_save_types_.value(id, get_save_album_cover_type());

}

bool AlbumCoverChoiceController::AutomaticCoverOverwritesFile(const Song &song) const {

  // The same as SaveCoverToFileAutomatic() without force_overwrite, the cover file in the album directory is not overwritten with a filename pattern unless overwriting is enabled.
  return !(song.source() == Song::Source::Collection && !cover_options_.cover_overwrite && get_save_album_cover_type() == CoverOptions::CoverType::Album && cover_options_.cover_filename == CoverOptions::CoverFilename::Pattern);

}

void AlbumCoverChoiceController::AlbumCoverFetched(const quint64 id, const AlbumCoverImageResult &result, const CoverSearchStatistics &statistics) {

  Q_UNUSED(statistics);

  // The search is not in the tasks anymore when the cover was set or unset while searching.
  SongList songs = cover_fetching_tasks_.take(id);
  const QStringList set_cover_files = cover_fetching_set_cover_files_.take(id);
  const CoverOptions::CoverType save_type = AutomaticCoverSaveType(id);
  cover_fetching_save_types_.remove(id);

  if (result.is_valid()) {
    const QScopedValueRollback<bool> saving_automatic_cover(saving_automatic_cover_, true);
    // The cover is saved once for each destination, and set for the other songs with the same destination, songs of the album in another directory get their own cover file when the cover is saved in the album directory.
    // The cover of collection songs is embedded in all files of the album at once, the cover of other songs is embedded in each file.
    QMap<QString, QUrl> cover_urls;
    QSet<QUrl> embedded_urls;
    bool collection_embedded = false;
    for (Song &song : songs) {
      if (SavesAutomaticCoverEmbedded(song, save_type)) {
        if (song.source() == Song::Source::Collection ? collection_embedded : embedded_urls.contains(song.url())) continue;
        if (song.source() == Song::Source::Collection) {
          collection_embedded = true;
        }
        else {
          embedded_urls.insert(song.url());
        }
        SaveCoverEmbeddedToCollectionSongs(song, result);
        continue;
      }
      const QString cover_filepath = CoverUtils::CoverFilePath(cover_options_, song.source(), song.effective_albumartist(), song.effective_album(), song.album_id(), QFileInfo(song.url().toLocalFile()).path(), result.cover_url, u"jpg"_s);
      // The cover file set by the user while searching is not overwritten, the file is only known here, with the URL of the result.
      if (AutomaticCoverOverwritesFile(song) && set_cover_files.contains(CanonicalFilePath(cover_filepath))) continue;
      if (!cover_urls.contains(cover_filepath)) {
        cover_urls.insert(cover_filepath, SaveCoverToFileAutomatic(&song, result));
      }
      const QUrl cover_url = cover_urls.value(cover_filepath);
      if (!cover_url.isEmpty()) SaveArtManualToSong(&song, cover_url);
    }
  }

  Q_EMIT AutomaticCoverSearchDone();

}

void AlbumCoverChoiceController::SaveArtEmbeddedToSong(Song *song, const bool art_embedded, const QList<QUrl> &urls) {

  if (!song->is_valid()) return;

  song->set_art_embedded(art_embedded);
  // Removing the embedded cover when the cover is unset should not reset art_unset.
  if (art_embedded) {
    song->set_art_unset(false);
  }

  if (song->source() == Song::Source::Collection) {
    // With the URLs of the files the cover was saved to, only the songs in those files are updated, instead of all the songs of the album.
    if (urls.isEmpty()) {
      collection_backend_->UpdateEmbeddedAlbumArtAsync(song->effective_albumartist(), song->album(), art_embedded);
    }
    else {
      collection_backend_->UpdateEmbeddedAlbumArtByUrlsAsync(urls, art_embedded);
    }
  }

  // The embedded cover is only removed when deleting the cover, which already reloads the current cover with the cover cleared or unset.
  // The song here was copied before that, so reloading it would restore the deleted cover state.
  if (art_embedded && *song == current_albumcover_loader_->last_song()) {
    current_albumcover_loader_->LoadAlbumCover(*song);
  }

}

void AlbumCoverChoiceController::SaveArtManualToSong(Song *song, const QUrl &art_manual) {

  if (!song->is_valid()) return;

  if (!saving_automatic_cover_) CancelAutomaticCoverSearch(*song, art_manual);

  song->set_art_manual(art_manual);
  song->set_art_unset(false);

  // Update the backends.
  switch (song->source()) {
    case Song::Source::Collection:
      collection_backend_->UpdateManualAlbumArtAsync(song->effective_albumartist(), song->album(), art_manual);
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
      StreamingServicePtr service = streaming_services_->ServiceBySource(song->source());
      if (!service) break;
      if (service->artists_collection_backend()) {
        service->artists_collection_backend()->UpdateManualAlbumArtAsync(song->effective_albumartist(), song->album(), art_manual);
      }
      if (service->albums_collection_backend()) {
        service->albums_collection_backend()->UpdateManualAlbumArtAsync(song->effective_albumartist(), song->album(), art_manual);
      }
      if (service->songs_collection_backend()) {
        service->songs_collection_backend()->UpdateManualAlbumArtAsync(song->effective_albumartist(), song->album(), art_manual);
      }
      break;
  }

  if (*song == current_albumcover_loader_->last_song()) {
    current_albumcover_loader_->LoadAlbumCover(*song);
  }

}

void AlbumCoverChoiceController::ClearAlbumCoverForSong(Song *song) {

  if (!song->is_valid()) return;

  song->set_art_unset(false);
  song->set_art_embedded(false);
  song->clear_art_automatic();
  song->clear_art_manual();

  if (song->source() == Song::Source::Collection) {
    collection_backend_->ClearAlbumArtAsync(song->effective_albumartist(), song->album(), false);
  }

  LoadCurrentAlbumCover(*song);

}

void AlbumCoverChoiceController::UnsetAlbumCoverForSong(Song *song) {

  if (!song->is_valid()) return;

  if (!saving_automatic_cover_) CancelAutomaticCoverSearch(*song);

  song->set_art_unset(true);
  song->set_art_embedded(false);
  song->clear_art_manual();
  song->clear_art_automatic();

  if (song->source() == Song::Source::Collection) {
    collection_backend_->UnsetAlbumArtAsync(song->effective_albumartist(), song->album());
  }

  LoadCurrentAlbumCover(*song);

}

void AlbumCoverChoiceController::LoadCurrentAlbumCover(const Song &song) {

  const Song &current_song = current_albumcover_loader_->last_song();

  if (song == current_song) {
    current_albumcover_loader_->LoadAlbumCover(song);
    return;
  }

  // The cover is changed for the whole album in the collection, so also reload it when another song from the album is the current song, like when the cover is changed from the album cover manager.
  if (song.source() == Song::Source::Collection && current_song.is_valid() && current_song.source() == song.source() && current_song.effective_albumartist() == song.effective_albumartist() && current_song.album() == song.album()) {
    Song album_song = current_song;
    album_song.set_art_unset(song.art_unset());
    album_song.set_art_embedded(song.art_embedded());
    album_song.set_art_automatic(song.art_automatic());
    album_song.set_art_manual(song.art_manual());
    current_albumcover_loader_->LoadAlbumCover(album_song);
  }

}

QUrl AlbumCoverChoiceController::SaveCoverToFileAutomatic(const Song *song, const AlbumCoverImageResult &result, const bool force_overwrite) {

  return SaveCoverToFileAutomatic(song->source(),
                                  song->effective_albumartist(),
                                  song->effective_album(),
                                  song->album_id(),
                                  QFileInfo(song->url().toLocalFile()).path(),
                                  result,
                                  force_overwrite);

}

QUrl AlbumCoverChoiceController::SaveCoverToFileAutomatic(const Song::Source source,
                                                          const QString &artist,
                                                          const QString &album,
                                                          const QString &album_id,
                                                          const QString &album_dir,
                                                          const AlbumCoverImageResult &result,
                                                          const bool force_overwrite) {

  QString filepath = CoverUtils::CoverFilePath(cover_options_, source, artist, album, album_id, album_dir, result.cover_url, u"jpg"_s);
  if (filepath.isEmpty()) return QUrl();

  QFile file(filepath);
  // Don't overwrite when saving in album dir if the filename is set to pattern unless "force_overwrite" is set.
  if (source == Song::Source::Collection && !cover_options_.cover_overwrite && !force_overwrite && get_save_album_cover_type() == CoverOptions::CoverType::Album && cover_options_.cover_filename == CoverOptions::CoverFilename::Pattern && file.exists()) {
    while (file.exists()) {
      QFileInfo fileinfo(file.fileName());
      file.setFileName(fileinfo.path() + "/0"_L1 + fileinfo.fileName());
    }
    filepath = file.fileName();
  }

  if (!result.image_data.isEmpty() && result.is_jpeg()) {
    QSaveFile save_file(filepath);
    if (save_file.open(QIODevice::WriteOnly)) {
      // A short write is a failure too, QSaveFile discards the file if it is not committed, so an existing cover is not left truncated.
      if (save_file.write(result.image_data) == result.image_data.size() && save_file.commit()) {
        return QUrl::fromLocalFile(filepath);
      }
      qLog(Error) << "Failed to write cover to file" << filepath << save_file.errorString();
      Q_EMIT Error(tr("Failed to write cover to file %1: %2").arg(filepath, save_file.errorString()));
    }
    else {
      qLog(Error) << "Failed to open cover file" << filepath << "for writing:" << save_file.errorString();
      Q_EMIT Error(tr("Failed to open cover file %1 for writing: %2").arg(filepath, save_file.errorString()));
    }
  }
  else {
    if (result.image.save(filepath, "JPG")) {
      return QUrl::fromLocalFile(filepath);
    }
  }

  return QUrl();

}

void AlbumCoverChoiceController::SaveCoverEmbeddedToCollectionSongs(const Song &song, const AlbumCoverImageResult &result) {

  // Empty cover data removes the embedded cover, so a result with only an image, like an image dropped on the cover, is encoded first, otherwise the existing embedded covers would be removed instead.
  if (result.image_data.isEmpty() && !result.image.isNull()) {
    const QByteArray image_data = ImageUtils::SaveImageToJpegData(result.image);
    if (image_data.isEmpty()) {
      qLog(Error) << "Could not encode the cover image for" << song.url();
      return;
    }
    SaveCoverEmbeddedToCollectionSongs(song, QString(), image_data, u"image/jpeg"_s);
    return;
  }

  SaveCoverEmbeddedToCollectionSongs(song, QString(), result.image_data, result.mime_type);

}

void AlbumCoverChoiceController::SaveCoverEmbeddedToCollectionSongs(const Song &song, const QString &cover_filename, const QByteArray &image_data, const QString &mime_type) {

  if (!saving_automatic_cover_) CancelAutomaticCoverSearch(song);

  if (song.source() == Song::Source::Collection) {
    // The songs of the album are looked up in another thread, the result of the automatic cover search is not saved when the cover is changed meanwhile.
    // The songs of the album are looked up by the effective album, which is the title for songs without an album, so that's the album of the songs the cover is embedded in.
    SharedPtr<std::atomic<bool>> cancelled;
    if (saving_automatic_cover_) {
      cancelled = make_shared<std::atomic<bool>>(false);
      Song album_song = song;
      album_song.set_album(song.effective_album());
      automatic_embedded_covers_.append(std::make_pair(album_song, cancelled));
    }
    SaveCoverEmbeddedToCollectionSongs(song.effective_albumartist(), song.effective_album(), cover_filename, image_data, mime_type, cancelled);
  }
  else {
    // The cover is saved in the file in the tagger thread, the result of the automatic cover search doesn't change the cover of the song when the cover is changed meanwhile.
    SharedPtr<std::atomic<bool>> cancelled;
    if (saving_automatic_cover_) {
      cancelled = make_shared<std::atomic<bool>>(false);
      automatic_embedded_covers_.append(std::make_pair(song, cancelled));
    }
    SaveCoverEmbeddedToSong(song, cover_filename, image_data, mime_type, cancelled);
  }

}

void AlbumCoverChoiceController::SaveCoverEmbeddedToCollectionSongs(const QString &effective_albumartist, const QString &effective_album, const QString &cover_filename, const QByteArray &image_data, const QString &mime_type) {

  SaveCoverEmbeddedToCollectionSongs(effective_albumartist, effective_album, cover_filename, image_data, mime_type, SharedPtr<std::atomic<bool>>());

}

void AlbumCoverChoiceController::SaveCoverEmbeddedToCollectionSongs(const QString &effective_albumartist, const QString &effective_album, const QString &cover_filename, const QByteArray &image_data, const QString &mime_type, const SharedPtr<std::atomic<bool>> &cancelled) {

  QFuture<SongList> future = QtConcurrent::run([collection_backend = collection_backend_, effective_albumartist, effective_album]() {
    const SongList songs = collection_backend->GetAlbumSongs(effective_albumartist, effective_album);
    // This is done in a concurrent thread so close the unique DB connection.
    collection_backend->Close();
    return songs;
  });
  QFutureWatcher<SongList> *watcher = new QFutureWatcher<SongList>(this);
  QObject::connect(watcher, &QFutureWatcher<SongList>::finished, this, [this, watcher, cover_filename, image_data, mime_type, cancelled]() {
    const SongList collection_songs = watcher->result();
    watcher->deleteLater();
    if (cancelled) {
      automatic_embedded_covers_.removeIf([&cancelled](const std::pair<Song, SharedPtr<std::atomic<bool>>> &automatic_embedded_cover) { return automatic_embedded_cover.second == cancelled; });
      if (cancelled->load()) return;
    }
    for (const Song &collection_song : collection_songs) {
      // The result can still be stopped for each file until it's saved in the file, the result is now only saved to the file, so it's stopped like the result for a file which is not in the collection.
      // A cover change for another file of the album doesn't stop saving the result to this file then.
      SharedPtr<std::atomic<bool>> file_cancelled;
      if (cancelled) {
        file_cancelled = make_shared<std::atomic<bool>>(false);
        Song file_song = collection_song;
        file_song.set_source(Song::Source::LocalFile);
        automatic_embedded_covers_.append(std::make_pair(file_song, file_cancelled));
      }
      SaveCoverEmbeddedToSong(collection_song, cover_filename, image_data, mime_type, file_cancelled);
    }
  });
  watcher->setFuture(future);

}

void AlbumCoverChoiceController::SaveCoverEmbeddedToSong(const Song &song, const QString &cover_filename, const QByteArray &image_data, const QString &mime_type) {

  SaveCoverEmbeddedToSong(song, cover_filename, image_data, mime_type, SharedPtr<std::atomic<bool>>());

}

void AlbumCoverChoiceController::SaveCoverEmbeddedToSong(const Song &song, const QString &cover_filename, const QByteArray &image_data, const QString &mime_type, const SharedPtr<std::atomic<bool>> &cancelled) {

  QMutexLocker l(&mutex_cover_save_tasks_);
  cover_save_tasks_.append(song);
  const bool art_embedded = !cover_filename.isEmpty() || !image_data.isEmpty();
  // The cover is not saved in the file when the result of the automatic cover search is stopped before it's saved, the file keeps the cover the user set.
  TaggerReplyPtr reply = tagger_client_->SaveCoverAsync(song.url().toLocalFile(), SaveTagCoverData(cover_filename, image_data, mime_type), cancelled);
  SharedPtr<QMetaObject::Connection> connection = make_shared<QMetaObject::Connection>();
  *connection = QObject::connect(&*reply, &TaggerReply::Finished, this, [this, reply, song, art_embedded, connection, cancelled]() {
    // Each save of a result has its own flag.
    if (cancelled) {
      automatic_embedded_covers_.removeIf([&cancelled](const std::pair<Song, SharedPtr<std::atomic<bool>>> &automatic_embedded_cover) { return automatic_embedded_cover.second == cancelled; });
    }
    // The result of an automatic cover search which was stopped while saving it doesn't change whether the song has an embedded cover, like after the user unset the cover.
    SaveEmbeddedCoverFinished(reply, song, art_embedded, cancelled && cancelled->load());
    QObject::disconnect(*connection);
  });

}

bool AlbumCoverChoiceController::IsKnownImageExtension(const QString &suffix) {

  static const QSet<QString> extensions = {u"png"_s, u"jpg"_s, u"jpeg"_s, u"bmp"_s, u"gif"_s, u"xpm"_s, u"pbm"_s, u"pgm"_s, u"ppm"_s, u"xbm"_s};

  return extensions.contains(suffix);

}

bool AlbumCoverChoiceController::CanAcceptDrag(const QDragEnterEvent *e) {

  const QList<QUrl> urls = e->mimeData()->urls();
  for (const QUrl &url : urls) {
    const QString suffix = QFileInfo(url.toLocalFile()).suffix().toLower();
    if (IsKnownImageExtension(suffix)) return true;
  }
  return e->mimeData()->hasImage();

}

void AlbumCoverChoiceController::SaveCover(Song *song, const QDropEvent *e) {

  const QList<QUrl> urls = e->mimeData()->urls();
  for (const QUrl &url : urls) {

    const QString filename = url.toLocalFile();
    const QString suffix = QFileInfo(filename).suffix().toLower();

    if (IsKnownImageExtension(suffix)) {
      if (get_save_album_cover_type() == CoverOptions::CoverType::Embedded && song->save_embedded_cover_supported()) {
        SaveCoverEmbeddedToCollectionSongs(*song, filename);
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

QUrl AlbumCoverChoiceController::SaveCoverAutomatic(Song *song, const AlbumCoverImageResult &result) {

  QUrl cover_url;
  switch (get_save_album_cover_type()) {
    case CoverOptions::CoverType::Embedded:{
      if (song->save_embedded_cover_supported()) {
        SaveCoverEmbeddedToCollectionSongs(*song, result);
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

void AlbumCoverChoiceController::SaveEmbeddedCoverFinished(TaggerReplyPtr reply, Song song, const bool art_embedded, const bool cancelled) {

  std::optional<bool> last_art_embedded;
  {
    QMutexLocker l(&mutex_cover_save_tasks_);
    // Only remove this save, saves to the same song can overlap, like when removing a cover right after setting it.
    if (!cover_save_tasks_.removeOne(song)) return;
    // The covers are saved in order, so the last successful save decides whether the song has an embedded cover, it is applied when the last pending save to the song finished, also when that save failed.
    // The result of an earlier save which is not applied yet is not applied after the cover was changed either, like an earlier automatic cover after the cover was unset.
    if (cancelled) {
      cover_save_results_.remove(song);
    }
    else if (reply->success()) {
      cover_save_results_.insert(song, art_embedded);
    }
    if (!cover_save_tasks_.contains(song) && cover_save_results_.contains(song)) {
      last_art_embedded = cover_save_results_.take(song);
    }
  }

  if (!reply->success() && !cancelled) {
    Q_EMIT Error(tr("Could not save cover to file %1.").arg(song.url().toLocalFile()));
  }

  // Only the songs in the file of this song are updated, the cover is saved to each file of the album separately, and an album without an album artist also matches the compilations with the same album name.
  if (last_art_embedded.has_value()) {
    SaveArtEmbeddedToSong(&song, last_art_embedded.value(), QList<QUrl>() << song.url());
  }

  Q_EMIT EmbeddedCoverSaved(song, reply->success());

}
