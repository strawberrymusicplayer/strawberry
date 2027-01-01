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

#ifndef ALBUMCOVERMANAGER_H
#define ALBUMCOVERMANAGER_H

#include "config.h"

#include <QtGlobal>
#include <QMainWindow>
#include <QObject>
#include <QAbstractItemModel>
#include <QList>
#include <QListWidgetItem>
#include <QMap>
#include <QHash>
#include <QMultiHash>
#include <QMultiMap>
#include <QQueue>
#include <QString>
#include <QImage>
#include <QIcon>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "tagger/taggerclient.h"
#include "albumcoverloaderoptions.h"
#include "albumcoverloaderresult.h"
#include "albumcoverchoicecontroller.h"
#include "coversearchstatistics.h"

class QTimer;
class QMimeData;
class QMenu;
class QAction;
class QProgressBar;
class QPushButton;
class QEvent;
class QCloseEvent;
class QShowEvent;

class NetworkAccessManager;
class CollectionBackend;
class AlbumCoverLoader;
class CurrentAlbumCoverLoader;
class CoverProviders;
class SongMimeData;
class AlbumCoverExport;
class AlbumCoverExporter;
class AlbumCoverFetcher;

class Ui_CoverManager;

class AlbumItem : public QListWidgetItem {
 public:
  AlbumItem(const QIcon &icon, const QString &text, QListWidget *parent = nullptr, int type = Type) : QListWidgetItem(icon, text, parent, type) {};
  QList<QUrl> urls;

 private:
  Q_DISABLE_COPY(AlbumItem)
};

class AlbumCoverManager : public QMainWindow {
  Q_OBJECT

  friend class AlbumCoverManagerTest;

 public:
  explicit AlbumCoverManager(const SharedPtr<NetworkAccessManager> network,
                             const SharedPtr<CollectionBackend> collection_backend,
                             const SharedPtr<TaggerClient> tagger_client,
                             const SharedPtr<AlbumCoverLoader> albumcover_loader,
                             const SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader,
                             const SharedPtr<CoverProviders> cover_providers,
                             const SharedPtr<StreamingServices> streaming_services,
                             QMainWindow *mainwindow,
                             QWidget *parent = nullptr);
  ~AlbumCoverManager() override;

  void Reset();
  void Init();
  void ReloadSettings();

  void Exit();

  void EnableCoversButtons();
  void DisableCoversButtons();

  SongList GetSongsInAlbum(const QModelIndex &idx) const;

  SharedPtr<CollectionBackend> collection_backend() const { return collection_backend_; }

 protected:
  void showEvent(QShowEvent *e) override;
  void closeEvent(QCloseEvent *e) override;

  bool eventFilter(QObject *obj, QEvent *e) override;

 private:
  enum ArtistItemType {
    All_Artists,
    Various_Artists,
    Specific_Artist
  };

  enum Role {
    Role_AlbumArtist = Qt::UserRole + 1,
    Role_Album,
    Role_Disc,
    Role_ArtEmbedded,
    Role_ArtAutomatic,
    Role_ArtManual,
    Role_ArtUnset,
    Role_Filetype,
    Role_CuePath,
    Role_ImageData,
    Role_Image,
    Role_CoverLoaded,
    Role_CoverAlbumArtist,
    Role_Compilation
  };

  enum class HideCovers {
    None,
    WithCovers,
    WithoutCovers
  };

  void LoadGeometry();
  void SaveSettings();

  bool ConfirmStop(const QString &text);
  void ListAlbums(QListWidgetItem *current);

  QString InitialPathForOpenCoverDialog(const QString &path_automatic, const QString &first_file_name) const;

  QList<QListWidgetItem*> SelectedAlbumItems() const;
  QModelIndexList SelectedAlbumIndexes() const;
  Song GetSingleSelectionAsSong();
  Song GetFirstSelectedAsSong();

  Song AlbumItemAsSong(QListWidgetItem *list_widget_item) { return AlbumItemAsSong(static_cast<AlbumItem*>(list_widget_item)); }
  static Song AlbumItemAsSong(AlbumItem *album_item);

  void UpdateAlbumArt(const SongList &songs, const bool reload);
  static bool SetAlbumArt(AlbumItem *album_item, const Song &song);
  void QueueAlbumCoverLoad(AlbumItem *album_item);
  void LoadAlbumCoverAsync(AlbumItem *album_item);
  void CancelAlbumCoverLoading(AlbumItem *album_item);

  void FetchCovers(const QList<AlbumItem*> &album_items, const bool batch);
  void CancelFetching(const QList<AlbumItem*> &album_items);
  void UpdateStatusText();
  bool ShouldHide(const AlbumItem &album_item, const QString &filter, const HideCovers hide_covers) const;
  void SaveAndSetCover(AlbumItem *album_item, const AlbumCoverImageResult &result);

  void SaveImageToAlbums(const AlbumCoverImageResult &result);

  SongList GetSongsInAlbums(const QModelIndexList &indexes) const;
  SongMimeData *GetMimeDataForAlbums(const QModelIndexList &indexes) const;

  bool ItemHasCover(const AlbumItem &album_item) const;
  static QString AlbumKey(const AlbumItem *album_item);
  QList<AlbumItem*> ItemsOfSameAlbum(AlbumItem *album_item) const;
  bool SaveEmbeddedCover(const AlbumItem *album_item) const;
  void StopUsingEmbeddedCover(AlbumItem *album_item, Song &song);

 Q_SIGNALS:
  void Error(const QString &error);
  void AddToPlaylist(QMimeData *data);

 private Q_SLOTS:
  void ArtistChanged(QListWidgetItem *current);
  void ConfirmArtistChange();
  void LoadAlbumCovers();
  void CollectionAlbumArtChanged(const SongList &songs);
  void CollectionSongsChanged(const SongList &songs);
  void AlbumCoverLoaded(const quint64 id, const AlbumCoverLoaderResult &result);
  void UpdateFilter();
  void FetchAlbumCovers();
  void ExportCovers();
  void AlbumCoverFetched(const quint64 id, const AlbumCoverImageResult &result, const CoverSearchStatistics &statistics);
  void CancelRequests();
  void AbortRequests();

  void FetchSingleCover();

  void LoadCoverFromFile();
  void SaveCoverToFile();
  void LoadCoverFromURL();
  void SearchForCover();
  void UnsetCover();
  void ClearCover();
  void DeleteCover();
  void ClearDeletedCoverFiles(AlbumItem *album_item, const Song &song);
  void ShowCover();

  void AlbumDoubleClicked(const QModelIndex &idx);
  void AddSelectedToPlaylist();
  void LoadSelectedToPlaylist();

  void UpdateCoverInList(AlbumItem *album_item, const QUrl &cover);
  void RemoveCoverInList(AlbumItem *album_item, const bool art_unset);
  void UpdateExportStatus(const int exported, const int skipped, const int max);

  void SaveEmbeddedCoverToFiles(AlbumItem *album_item, const SaveTagCoverData &save_tag_cover_data, const bool art_embedded);
  quint64 AddCoverSave(AlbumItem *album_item, const bool art_embedded);
  void SaveEmbeddedCoverFinished(TaggerReplyPtr reply, const quint64 id, const QUrl &url);

 private:
  Ui_CoverManager *ui_;
  QMainWindow *mainwindow_;

  const SharedPtr<NetworkAccessManager> network_;
  const SharedPtr<CollectionBackend> collection_backend_;
  const SharedPtr<TaggerClient> tagger_client_;
  const SharedPtr<AlbumCoverLoader> albumcover_loader_;
  const SharedPtr<CoverProviders> cover_providers_;

  AlbumCoverChoiceController *album_cover_choice_controller_;
  QTimer *timer_album_cover_load_;

  QAction *filter_all_;
  QAction *filter_with_covers_;
  QAction *filter_without_covers_;

  QMultiHash<QString, AlbumItem*> album_items_;

  QQueue<AlbumItem*> cover_loading_pending_;
  QMap<quint64, AlbumItem*> cover_loading_tasks_;

  AlbumCoverFetcher *cover_fetcher_;
  QMap<quint64, QList<AlbumItem*>> cover_fetching_tasks_;
  CoverSearchStatistics fetch_statistics_;

  AlbumCoverExport *cover_export_;
  AlbumCoverExporter *cover_exporter_;

  QIcon artist_icon_;
  QIcon all_artists_icon_;
  const QImage image_nocover_thumbnail_;
  const QIcon icon_nocover_item_;

  QMenu *context_menu_;
  QList<QListWidgetItem*> context_menu_items_;

  QProgressBar *progress_bar_;
  QPushButton *abort_progress_;
  int jobs_;
  bool exiting_;

  struct CoverSave {
    AlbumItem *album_item = nullptr;
    Song song;
    bool art_embedded = false;
    QList<QUrl> pending_urls;
    QList<QUrl> saved_urls;
  };
  QHash<quint64, CoverSave> cover_saves_;

  QListWidgetItem *all_artists_;
  QListWidgetItem *listed_artist_;
  bool artist_change_pending_;

  AlbumCoverLoaderOptions::Types cover_types_;
};

#endif  // ALBUMCOVERMANAGER_H
