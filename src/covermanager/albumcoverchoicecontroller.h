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

#ifndef ALBUMCOVERCHOICECONTROLLER_H
#define ALBUMCOVERCHOICECONTROLLER_H

#include "config.h"

#include <optional>
#include <utility>

#include <QtGlobal>
#include <QObject>
#include <QWidget>
#include <QPair>
#include <QSet>
#include <QList>
#include <QMap>
#include <QHash>
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QImage>
#include <QMutex>

#include "core/song.h"
#include "tagger/taggerclient.h"
#include "utilities/coveroptions.h"
#include "albumcoverloaderoptions.h"
#include "albumcoverimageresult.h"
#include "confirmedcoverfiles.h"

class QFileDialog;
class QThreadPool;
class QAction;
class QActionGroup;
class QMenu;
class QDragEnterEvent;
class QDropEvent;

class NetworkAccessManager;
class CollectionBackend;
class AlbumCoverLoader;
class CurrentAlbumCoverLoader;
class CoverProviders;
class AlbumCoverFetcher;
class AlbumCoverSearcher;
class CoverFromURLDialog;
struct CoverSearchStatistics;
class StreamingServices;

class AlbumCoverChoiceController : public QWidget {
  Q_OBJECT

 public:
  explicit AlbumCoverChoiceController(QWidget *parent = nullptr);
  ~AlbumCoverChoiceController() override;

  void Init(const SharedPtr<NetworkAccessManager> network,
            const SharedPtr<TaggerClient> tagger_client,
            const SharedPtr<CollectionBackend> collection_backend,
            const SharedPtr<AlbumCoverLoader> albumcover_loader,
            const SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader,
            const SharedPtr<CoverProviders> cover_providers,
            const SharedPtr<StreamingServices> streaming_services);

  void ReloadSettings();

  CoverOptions::CoverType get_save_album_cover_type() const { return (save_embedded_cover_override_ ? CoverOptions::CoverType::Embedded : cover_options_.cover_type); }
  CoverOptions::CoverType get_collection_save_album_cover_type() const { return cover_options_.cover_type; }

  QAction *cover_from_file_action() const { return cover_from_file_; }
  QAction *cover_to_file_action() const { return cover_to_file_; }
  QAction *cover_from_url_action() const { return cover_from_url_; }
  QAction *search_for_cover_action() const { return search_for_cover_; }
  QAction *unset_cover_action() const { return unset_cover_; }
  QAction *delete_cover_action() const { return delete_cover_; }
  QAction *clear_cover_action() const { return clear_cover_; }
  QAction *show_cover_action() const { return show_cover_; }
  QAction *search_cover_auto_action() const { return search_cover_auto_; }

  QList<QAction*> GetAllActions();

  AlbumCoverImageResult LoadImageFromFile(Song &song);
  AlbumCoverImageResult LoadImageFromFile(const QString &cover_file);
  AlbumCoverImageResult LoadImageFromDrop(const QDropEvent *e);
  QUrl LoadCoverFromFile(Song &song);

  void SaveCoverToFileManual(const Song &song, const AlbumCoverImageResult result);  // clazy:exclude=function-args-by-ref

  bool SaveCoverToChosenFile(const QString &filename, const AlbumCoverImageResult &result);

  void LoadCoverFromURL(Song &song);
  AlbumCoverImageResult LoadImageFromURL();

  void SearchForCover(Song &song);
  AlbumCoverImageResult SearchForImage(Song &song);

  void UnsetCover(Song &song);

  void ClearCover(Song &song);

  bool DeleteCover(Song &song, const bool unset = false, const ConfirmedCoverFiles &confirmed_files = ConfirmedCoverFiles(), const QList<QUrl> &urls = QList<QUrl>());

  static QStringList CoverFilesOutsideCache(const SongList &songs);

  QStringList CoverFilesOfOtherDiscs(const SongList &songs) const;

  std::optional<ConfirmedCoverFiles> ConfirmDeleteCover(const SongList &songs, const SongList &other_deleted_songs = SongList());

  bool CanDeleteCovers(const SongList &songs, const ConfirmedCoverFiles &confirmed_files);

  bool CanDeleteCovers(const QList<std::pair<Song, ConfirmedCoverFiles>> &songs);

  QList<QUrl> ReplacedCoversInCache(const Song &song, const QList<QUrl> &urls) const;

  static bool CanDeleteCoverFile(const Song::Source source, const QString &filename, const ConfirmedCoverFiles &confirmed_files);

  void ShowCover(const Song &song, const QImage &image = QImage());
  void ShowCover(const Song &song, const QPixmap &pixmap);

  quint64 SearchCoverAutomatically(const Song &song);

  void SaveArtEmbeddedToSong(Song &song, const bool art_embedded, const QList<QUrl> &urls = QList<QUrl>());
  void SaveArtAutomaticToSong(Song &song, const QUrl &art_automatic);
  void SaveArtManualToSong(Song &song, const QUrl &art_manual);
  void ClearAlbumCoverForSong(Song &song);
  void UnsetAlbumCoverForSong(Song &song);

  void SaveCover(Song &song, const QDropEvent *e);

  QUrl SaveCoverAutomatic(Song &song, const AlbumCoverImageResult &result);

  QString CoverFilePath(const Song &song, const QUrl &cover_url) const;

  QUrl SaveCoverToFileAutomatic(const Song &song, const AlbumCoverImageResult &result, const bool force_overwrite = false);
  QUrl SaveCoverToFileAutomatic(const Song::Source source, const QString &artist, const QString &album, const int disc, const QString &album_id, const QString &album_dir, const AlbumCoverImageResult &result, const bool force_overwrite = false);

  void SaveCoverEmbeddedToCollectionSongs(const Song &song, const AlbumCoverImageResult &result);
  void SaveCoverEmbeddedToCollectionSongs(const Song &song, const QString &cover_filename, const QByteArray &image_data = QByteArray(), const QString &mime_type = QString());
  void SaveCoverEmbeddedToCollectionSongs(const QString &effective_albumartist, const QString &effective_album, const int disc, const QString &cover_filename, const QByteArray &image_data = QByteArray(), const QString &mime_type = QString());
  void SaveCoverEmbeddedToSong(const Song &song, const QString &cover_filename, const QByteArray &image_data, const QString &mime_type = QString());

  quint64 NextCoverSaveId();
  bool CoverRemovedSinceSave(const Song &song, const quint64 cover_save_id) const;

  static bool CanAcceptDrag(const QDragEnterEvent *e);

 public Q_SLOTS:
  void set_save_embedded_cover_override(const bool value) { save_embedded_cover_override_ = value; }

 private Q_SLOTS:
  void AlbumCoverFetched(const quint64 id, const AlbumCoverImageResult &result, const CoverSearchStatistics &statistics);
  void SaveEmbeddedCoverFinished(TaggerReplyPtr reply, Song song, const bool art_embedded, const quint64 cover_save_id);

 Q_SIGNALS:
  void Error(const QString &error);
  void AutomaticCoverSearchDone();
  void EmbeddedCoverSaved(const Song &song, const bool success);

 private:
  static void UpdateManualArt(const SharedPtr<CollectionBackend> collection_backend, const Song &song, const QUrl &art_manual);
  static QString GetInitialPathForFileDialog(const Song &song, const QString &filename);
  bool IsCoverOfCurrentSong(const Song &song) const;
  void LoadCurrentAlbumCover(const Song &song);
  void ClearDeletedAlbumCover(Song &song, const QList<QUrl> &urls, const QList<QUrl> &art_urls);
  bool SaveCoverDataToFile(const QString &filename, const QByteArray &image_data);
  void SaveCoverEmbeddedToSong(const Song &song, const QString &cover_filename, const QByteArray &image_data, const QString &mime_type, const quint64 cover_save_id);
  void SaveCoverFileToCollectionSongs(const SongList &songs, const QString &cover_filename, const QByteArray &image_data, const QString &mime_type);
  static QString FileCoverKey(const Song::Source source, const QUrl &url);
  static QString AlbumCoverKey(const Song &song);
  void CoverRemoved(const Song &song);

  static bool IsKnownImageExtension(const QString &suffix);
  static bool CanChangeAlbumCover(const Song &song);
  static bool HasCoverOrIsUnset(const Song &song);
  bool CoverChangedWhileSearching(const Song &song);
  static bool IsInCoverCache(const Song::Source source, const QString &filename);
  bool DeleteCoverFile(const Song::Source source, const QUrl &url, const ConfirmedCoverFiles &confirmed_files);

  SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader_;
  SharedPtr<NetworkAccessManager> network_;
  SharedPtr<TaggerClient> tagger_client_;
  SharedPtr<CollectionBackend> collection_backend_;
  SharedPtr<StreamingServices> streaming_services_;

  AlbumCoverSearcher *cover_searcher_;
  AlbumCoverFetcher *cover_fetcher_;

  QFileDialog *save_file_dialog_;
  CoverFromURLDialog *cover_from_url_dialog_;

  QAction *cover_from_file_;
  QAction *cover_to_file_;
  QAction *cover_from_url_;
  QAction *search_for_cover_;
  QAction *separator1_;
  QAction *unset_cover_;
  QAction *delete_cover_;
  QAction *clear_cover_;
  QAction *separator2_;
  QAction *show_cover_;
  QAction *search_cover_auto_;

  QMap<quint64, SongList> cover_fetching_tasks_;
  QList<Song> cover_save_tasks_;
  QHash<Song, bool> cover_save_results_;
  QMutex mutex_cover_save_tasks_;
  QThreadPool *cover_save_thread_pool_;
  quint64 last_cover_save_id_;
  QHash<QString, quint64> removed_covers_;

  CoverOptions cover_options_;
  bool save_embedded_cover_override_;

  AlbumCoverLoaderOptions::Types cover_types_;
};

#endif  // ALBUMCOVERCHOICECONTROLLER_H
