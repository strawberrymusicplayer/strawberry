/*
 * Strawberry Music Player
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

#include <memory>
#include <functional>
#include <algorithm>
#include <utility>
#include <optional>
#include <chrono>

#include <QObject>
#include <QtGlobal>
#include <QtAlgorithms>
#include <QtConcurrentRun>
#include <QThread>
#include <QMutex>
#include <QFuture>
#include <QFutureWatcher>
#include <QDataStream>
#include <QMimeData>
#include <QIODevice>
#include <QList>
#include <QSet>
#include <QHash>
#include <QMap>
#include <QPair>
#include <QMetaType>
#include <QVariant>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QImage>
#include <QChar>
#include <QRegularExpression>
#include <QPixmapCache>
#include <QGuiApplication>
#include <QNetworkDiskCache>
#include <QSettings>
#include <QTimer>

#include "includes/scoped_ptr.h"
#include "includes/shared_ptr.h"
#include "constants/collectionsettings.h"
#include "core/logging.h"
#include "core/standardpaths.h"
#include "core/database.h"
#include "core/iconloader.h"
#include "core/settings.h"
#include "core/songmimedata.h"
#include "core/scopedflag.h"
#include "collectionquery.h"
#include "collectionbackend.h"
#include "collectiondirectorymodel.h"
#include "collectionitem.h"
#include "collectionmodel.h"
#include "collectionmodelupdate.h"
#include "collectionfilter.h"
#include "covermanager/albumcoverloaderoptions.h"
#include "covermanager/albumcoverloaderresult.h"
#include "covermanager/albumcoverloader.h"

using namespace std::chrono_literals;
using namespace Qt::Literals::StringLiterals;

const int CollectionModel::kPrettyCoverSize = 32;

namespace {
constexpr char kPixmapDiskCacheDir[] = "pixmapcache";
constexpr char kVariousArtists[] = "Various artists";
}  // namespace

CollectionModel::CollectionModel(const SharedPtr<CollectionBackend> backend, const SharedPtr<AlbumCoverLoader> albumcover_loader, QObject *parent)
    : SimpleTreeModel<CollectionItem>(new CollectionItem(this), parent),
      backend_(backend),
      albumcover_loader_(albumcover_loader),
      dir_model_(new CollectionDirectoryModel(backend, this)),
      filter_(new CollectionFilter(this)),
      timer_update_(new QTimer(this)),
      pixmap_no_cover_device_pixel_ratio_(0),
      icon_artist_(IconLoader::Load(u"folder-sound"_s)),
      use_disk_cache_(false),
      cover_types_(AlbumCoverLoaderOptions::LoadTypes()),
      total_song_count_(0),
      total_artist_count_(0),
      total_album_count_(0),
      loading_(false),
      bulk_mode_(false),
      filter_update_pending_(false),
      icon_disk_cache_(new QNetworkDiskCache(this)) {

  setObjectName(backend_->source() == Song::Source::Collection ? QLatin1String(QObject::metaObject()->className()) : QStringLiteral("%1%2").arg(Song::DescriptionForSource(backend_->source()), QLatin1String(QObject::metaObject()->className())));

  filter_->setSourceModel(this);
  filter_->setSortRole(Role_SortText);
  filter_->sort(0);

  if (albumcover_loader_) {
    QObject::connect(&*albumcover_loader_, &AlbumCoverLoader::AlbumCoverLoaded, this, &CollectionModel::AlbumCoverLoaded);
  }

  NoCoverPixmap();

  icon_disk_cache_->setCacheDirectory(StandardPaths::WritableLocation(StandardPaths::StandardLocation::CacheLocation) + u'/' + QLatin1String(kPixmapDiskCacheDir) + u'-' + Song::TextForSource(backend_->source()));

  QObject::connect(&*backend_, &CollectionBackend::SongsAdded, this, &CollectionModel::AddReAddOrUpdate);
  QObject::connect(&*backend_, &CollectionBackend::SongsChanged, this, &CollectionModel::AddReAddOrUpdate);
  QObject::connect(&*backend_, &CollectionBackend::SongsDeleted, this, &CollectionModel::RemoveSongs);
  QObject::connect(&*backend_, &CollectionBackend::DatabaseReset, this, &CollectionModel::ScheduleReset);
  QObject::connect(&*backend_, &CollectionBackend::TotalSongCountUpdated, this, &CollectionModel::TotalSongCountUpdatedSlot);
  QObject::connect(&*backend_, &CollectionBackend::TotalArtistCountUpdated, this, &CollectionModel::TotalArtistCountUpdatedSlot);
  QObject::connect(&*backend_, &CollectionBackend::TotalAlbumCountUpdated, this, &CollectionModel::TotalAlbumCountUpdatedSlot);
  QObject::connect(&*backend_, &CollectionBackend::SongsStatisticsChanged, this, &CollectionModel::AddReAddOrUpdate);
  QObject::connect(&*backend_, &CollectionBackend::SongsRatingChanged, this, &CollectionModel::AddReAddOrUpdate);
  QObject::connect(&*backend_, &CollectionBackend::SongsLyricsChanged, this, &CollectionModel::AddReAddOrUpdate);
  QObject::connect(&*backend_, &CollectionBackend::AlbumArtChanged, this, &CollectionModel::AlbumArtChanged);

  backend_->UpdateTotalSongCountAsync();
  backend_->UpdateTotalArtistCountAsync();
  backend_->UpdateTotalAlbumCountAsync();

  timer_update_->setSingleShot(false);
  timer_update_->setInterval(20ms);
  QObject::connect(timer_update_, &QTimer::timeout, this, &CollectionModel::ProcessUpdate);

  ReloadSettings();

}

CollectionModel::~CollectionModel() {

  qLog(Debug) << "Collection model" << this << "deleted";

  beginResetModel();
  Clear();
  endResetModel();

}

void CollectionModel::Init() {
  ScheduleReset();
}

void CollectionModel::Reset() {
  ScheduleReset();
}

// Waits until the songs which are loaded are loaded, like before the tables are removed.
void CollectionModel::WaitForLoadingSongs() {

  // The songs are loaded in the thread pool, the task has the backend, so it also loads the songs after the model was deleted.
  const QList<QFutureWatcherBase*> watchers = findChildren<QFutureWatcherBase*>(Qt::FindDirectChildrenOnly);
  for (QFutureWatcherBase *watcher : watchers) {
    watcher->waitForFinished();
  }

}

void CollectionModel::Clear() {

  if (root_) {
    delete root_;
    root_ = nullptr;
  }
  song_nodes_.clear();
  container_nodes_[0].clear();
  container_nodes_[1].clear();
  container_nodes_[2].clear();
  divider_nodes_.clear();
  pending_art_.clear();
  pending_cache_keys_.clear();

}

void CollectionModel::BeginReset() {

  beginResetModel();
  Clear();
  Q_ASSERT(root_ == nullptr);
  root_ = new CollectionItem(this);

}

void CollectionModel::EndReset() {

  endResetModel();

}

void CollectionModel::ResetInternal() {

  loading_ = true;

  // Begin the reset before switching to the new options, so the items that are about to be removed are still described with the options they were built with.
  BeginReset();

  options_active_ = options_current_;

  // Show a loading indicator in the model.
  CollectionItem *loading = new CollectionItem(CollectionItem::Type::LoadingIndicator, root_);
  loading->display_text = tr("Loading...");
  EndReset();

  LoadSongsFromSqlAsync();

}

// Returns the index of the song with the given ID, or an invalid index if it isn't in the model.
QModelIndex CollectionModel::IndexOfSong(const int song_id) const {

  const QMap<int, CollectionItem*>::const_iterator it = song_nodes_.constFind(song_id);
  if (it == song_nodes_.constEnd()) return QModelIndex();

  return ItemToIndex(it.value());

}

void CollectionModel::ReloadSettings() {

  Settings settings;
  settings.beginGroup(CollectionSettings::kSettingsGroup);
  const bool show_pretty_covers = settings.value(CollectionSettings::kPrettyCovers, CollectionSettings::kDefaultPrettyCovers).toBool();
  const bool show_dividers = settings.value(CollectionSettings::kShowDividers, CollectionSettings::kDefaultShowDividers).toBool();
  const bool show_various_artists = settings.value(CollectionSettings::kVariousArtists, CollectionSettings::kDefaultVariousArtists).toBool();
  const bool sort_skip_articles_for_artists = settings.value(CollectionSettings::kSkipArticlesForArtists, CollectionSettings::kDefaultSkipArticlesForArtists).toBool();
  const bool sort_skip_articles_for_albums = settings.value(CollectionSettings::kSkipArticlesForAlbums, CollectionSettings::kDefaultSkipArticlesForAlbums).toBool();
  const bool use_sort_tags = settings.value(CollectionSettings::kUseSortTags, CollectionSettings::kDefaultUseSortTags).toBool();

  use_disk_cache_ = settings.value(CollectionSettings::kSettingsDiskCacheEnable, CollectionSettings::kDefaultSettingsDiskCacheEnable).toBool();
  const qint64 cache_size_kb = MaximumCacheSize(settings, CollectionSettings::kSettingsCacheSize, CollectionSettings::kSettingsCacheSizeUnit, CollectionSettings::kSettingsCacheSizeDefault) / 1024;
  QPixmapCache::setCacheLimit(static_cast<int>(std::max<qint64>(cache_size_kb, CollectionSettings::kSettingsCacheSizeMinimumKB)));
  if (icon_disk_cache_) {
    icon_disk_cache_->setMaximumCacheSize(MaximumCacheSize(settings, CollectionSettings::kSettingsDiskCacheSize, CollectionSettings::kSettingsDiskCacheSizeUnit, CollectionSettings::kSettingsDiskCacheSizeDefault));
  }

  settings.endGroup();

  // The thumbnails could be of a type of cover which is no longer used, or of another type than the first one now.
  const AlbumCoverLoaderOptions::Types cover_types = AlbumCoverLoaderOptions::LoadTypes();
  const bool cover_types_changed = cover_types != cover_types_;
  cover_types_ = cover_types;

  if (show_pretty_covers != options_current_.show_pretty_covers ||
      show_dividers != options_current_.show_dividers ||
      show_various_artists != options_current_.show_various_artists ||
      sort_skip_articles_for_artists != options_current_.sort_skip_articles_for_artists ||
      sort_skip_articles_for_albums != options_current_.sort_skip_articles_for_albums ||
      use_sort_tags != options_current_.use_sort_tags) {
    options_current_.show_pretty_covers = show_pretty_covers;
    options_current_.show_dividers = show_dividers;
    options_current_.show_various_artists = show_various_artists;
    options_current_.sort_skip_articles_for_artists = sort_skip_articles_for_artists;
    options_current_.sort_skip_articles_for_albums = sort_skip_articles_for_albums;
    options_current_.use_sort_tags = use_sort_tags;
    ScheduleReset();
  }

  if (cover_types_changed) {
    ClearIconDiskCache();
  }
  else if (!use_disk_cache_ && icon_disk_cache_) {
    // The thumbnails in the pixmap cache are still used without the disk cache.
    icon_disk_cache_->clear();
  }

}

void CollectionModel::SetGroupBy(const Grouping g, const std::optional<bool> separate_albums_by_grouping) {

  options_current_.group_by = g;
  if (separate_albums_by_grouping) {
    options_current_.separate_albums_by_grouping = separate_albums_by_grouping.value();
  }

  ScheduleReset();

  Q_EMIT GroupingChanged(g, options_current_.separate_albums_by_grouping);

}

QVariant CollectionModel::data(const QModelIndex &idx, const int role) const {

  return data(IndexToItem(idx), role);

}

QVariant CollectionModel::data(CollectionItem *item, const int role) const {

  GroupBy container_group_by = item->type == CollectionItem::Type::Container ? options_active_.group_by[item->container_level] : GroupBy::None;

  switch (role) {
    case Qt::DisplayRole:
    case Qt::ToolTipRole:
      return item->DisplayText();

    case Qt::DecorationRole:
      switch (item->type) {
        case CollectionItem::Type::Container:
          switch (container_group_by) {
            case GroupBy::Album:
            case GroupBy::AlbumDisc:
            case GroupBy::YearAlbum:
            case GroupBy::YearAlbumDisc:
            case GroupBy::OriginalYearAlbum:
            case GroupBy::OriginalYearAlbumDisc:
              return options_active_.show_pretty_covers ? const_cast<CollectionModel*>(this)->AlbumIcon(item) : QVariant();
            case GroupBy::Artist:
            case GroupBy::AlbumArtist:
              return icon_artist_;
            default:
              break;
          }
          break;
        default:
          break;
      }
      break;

    case Role_Type:
      return QVariant::fromValue(item->type);

    case Role_IsDivider:
      return item->type == CollectionItem::Type::Divider;

    case Role_ContainerType:
      return static_cast<int>(container_group_by);

    case Role_ContainerKey:
      return item->container_key;

    case Role_Editable:{
      if (item->type == CollectionItem::Type::Container) {
        // If we have even one non editable item as a child, we ourselves are not available for edit
        if (item->children.isEmpty()) {
          return false;
        }
        if (std::any_of(item->children.begin(), item->children.end(), [this, role](CollectionItem *child) { return !data(child, role).toBool(); })) {
          return false;
        }
        return true;
      }
      if (item->type == CollectionItem::Type::Song) {
        return item->metadata.IsEditable();
      }
      return false;
    }

    case Role_IsExplicit:
      return item->type == CollectionItem::Type::Song && item->metadata.is_explicit();

    case Role_SortText:
      return item->SortText();
    default:
      return QVariant();
  }

  return QVariant();

}

Qt::ItemFlags CollectionModel::flags(const QModelIndex &idx) const {

  switch (IndexToItem(idx)->type) {
    case CollectionItem::Type::LoadingIndicator:
    case CollectionItem::Type::Divider:
      return Qt::ItemIsEnabled | Qt::ItemNeverHasChildren;
    case CollectionItem::Type::Container:
    case CollectionItem::Type::Song:
      return Qt::ItemIsSelectable | Qt::ItemIsEnabled | Qt::ItemIsDragEnabled;
    case CollectionItem::Type::Root:
    default:
      return Qt::ItemIsEnabled;
  }

}

QStringList CollectionModel::mimeTypes() const {
  return QStringList() << u"text/uri-list"_s;
}

QMimeData *CollectionModel::mimeData(const QModelIndexList &indexes) const {

  if (indexes.isEmpty()) return nullptr;

  SongList songs;
  QSet<int> song_ids;
  QList<QUrl> urls;
  for (const QModelIndex &idx : indexes) {
    GetChildSongs(IndexToItem(idx), songs, song_ids, urls);
  }

  SongMimeData *song_mime_data = new SongMimeData;
  song_mime_data->setUrls(urls);
  song_mime_data->backend = backend_;
  song_mime_data->songs = songs;
  song_mime_data->name_for_new_playlist_ = Song::GetNameForNewPlaylist(songs);

  return song_mime_data;

}

void CollectionModel::AddReAddOrUpdate(const SongList &songs) {

  ScheduleUpdate(CollectionModelUpdate::Type::AddReAddOrUpdate, songs);

}

void CollectionModel::RemoveSongs(const SongList &songs) {

  ScheduleRemoveSongs(songs);

}

void CollectionModel::ScheduleUpdate(const CollectionModelUpdate::Type type, const SongList &songs) {

  if (type == CollectionModelUpdate::Type::Reset) {
    updates_.enqueue(CollectionModelUpdate(type));
  }
  else {
    for (qint64 i = 0; i < songs.count(); i += 400LL) {
      const qint64 number = std::min(songs.count() - i, 400LL);
      const SongList songs_to_queue = songs.mid(i, number);
      updates_.enqueue(CollectionModelUpdate(type, songs_to_queue));
    }
  }

  if (!timer_update_->isActive()) {
    timer_update_->start();
  }

}

void CollectionModel::ScheduleReset() {

  // Only a reset last in the queue can be used for this one, updates queued after a reset contain older songs than it loads, and need a new reset after them.
  if (!updates_.isEmpty() && updates_.constLast().type == CollectionModelUpdate::Type::Reset) return;

  ScheduleUpdate(CollectionModelUpdate::Type::Reset);

}

void CollectionModel::ScheduleRemoveSongs(const SongList &songs) {

  ScheduleUpdate(CollectionModelUpdate::Type::Remove, songs);

}

void CollectionModel::ProcessUpdate() {

  if (loading_ || updates_.isEmpty()) {
    timer_update_->stop();
    return;
  }

  // Bulk-update threshold, measured in PENDING SONGS (not queue entries: the queue is just an artifact of 400-song chunking, so a queue-length test would trip on a handful of tiny updates yet miss one large one).
  // Above this many pending songs we drain the queued run in one layout-change transaction, suppressing the per-row begin/end{Insert,Remove}Rows (and dataChanged) signals.
  // Without this, every per-row signal makes an attached QTreeView rebuild its internal item bookkeeping (and a QSortFilterProxyModel re-evaluate filterAcceptsRow);
  // when a large streaming-service metadata batch fans out into thousands of remove/add pairs the cost is O(rows) per signal and the UI freezes.
  // A single layoutAboutToBeChanged/layoutChanged pair collapses it into one relayout, and unlike a model reset it keeps view state alive:
  // persistent indexes are remapped by item identity below, so selection, scroll position and expanded containers survive.
  // The hang is view-driven, not filter-driven, so this is deliberately NOT gated on an active filter. The value is a tunable heuristic.
  constexpr int kBulkUpdateSongThreshold = 1000;

  // Count only up to the first Reset: the bulk drain below stops there, so songs queued behind a Reset belong to a later tick and must not pull this run over the threshold.
  int pending_songs = 0;
  for (const CollectionModelUpdate &update : std::as_const(updates_)) {
    if (update.type == CollectionModelUpdate::Type::Reset) break;
    pending_songs += static_cast<int>(update.songs.count());
  }

  // A Reset carries its own begin/endResetModel transaction (asynchronously, via the SQL reload) and raises loading_, after which the *Internal handlers early-return.
  // It must therefore never be folded into a bulk transaction: the unconditional dequeue below would otherwise drop every update queued behind it.
  // Dispatch a leading Reset on its own, and stop a bulk drain as soon as one surfaces so it is handled on the next tick.
  if (updates_.constFirst().type == CollectionModelUpdate::Type::Reset) {
    DispatchUpdate(updates_.dequeue());
  }
  else if (pending_songs >= kBulkUpdateSongThreshold) {
    // Identities must be captured after layoutAboutToBeChanged: attached views and proxies create their own persistent indexes in their slots,
    // and those have to be in persistentIndexList() so they get remapped too.
    Q_EMIT layoutAboutToBeChanged();
    const QModelIndexList old_persistent_indexes = persistentIndexList();
    QList<ItemIdentity> identities;
    identities.reserve(old_persistent_indexes.count());
    for (const QModelIndex &old_idx : old_persistent_indexes) {
      identities << CaptureItemIdentity(old_idx);
    }
    {
      // Scoped so bulk_mode_ cannot get stuck on if a dispatch returns early inside the transaction.
      ScopedFlag bulk(bulk_mode_);
      while (!updates_.isEmpty() && updates_.constFirst().type != CollectionModelUpdate::Type::Reset) {
        DispatchUpdate(updates_.dequeue());
      }
    }
    QModelIndexList new_persistent_indexes;
    new_persistent_indexes.reserve(old_persistent_indexes.count());
    for (const ItemIdentity &identity : std::as_const(identities)) {
      new_persistent_indexes << ResolveItemIdentity(identity);
    }
    changePersistentIndexList(old_persistent_indexes, new_persistent_indexes);
    Q_EMIT layoutChanged();
  }
  else {
    DispatchUpdate(updates_.dequeue());
  }

  if (updates_.isEmpty()) {
    timer_update_->stop();
    // Most updates are changes of the statistics, which aren't used by the filter options, so don't go through all songs for these.
    if (filter_update_pending_) {
      filter_update_pending_ = false;
      filter_->SongsChanged();
    }
  }

}

CollectionModel::ItemIdentity CollectionModel::CaptureItemIdentity(const QModelIndex &idx) const {

  if (!idx.isValid()) return ItemIdentity();

  CollectionItem *item = IndexToItem(idx);
  if (!item || !item->parent) return ItemIdentity();

  ItemIdentity identity;
  identity.type = item->type;
  switch (item->type) {
    case CollectionItem::Type::Song:
      identity.song_id = item->metadata.id();
      break;
    case CollectionItem::Type::Container:
      if (IsCompilationArtistNode(item)) {
        identity.compilation_artist = true;
        identity.compilation_artist_parent_is_root = item->parent == root_;
        if (!identity.compilation_artist_parent_is_root) {
          identity.container_level = item->parent->container_level;
          identity.container_key = item->parent->container_key;
        }
      }
      else {
        identity.container_level = item->container_level;
        identity.container_key = item->container_key;
      }
      break;
    case CollectionItem::Type::Divider:
      identity.container_key = item->container_key;
      break;
    default:
      break;
  }

  return identity;

}

QModelIndex CollectionModel::ResolveItemIdentity(const ItemIdentity &identity) const {

  switch (identity.type) {
    case CollectionItem::Type::Song:
      if (!song_nodes_.contains(identity.song_id)) return QModelIndex();
      return ItemToIndex(song_nodes_.value(identity.song_id));
    case CollectionItem::Type::Container:
      if (identity.compilation_artist) {
        // A compilation-artist node nested under another compilation-artist node has no entry in container_nodes_ and resolves to invalid.
        CollectionItem *new_parent = identity.compilation_artist_parent_is_root ? root_ : (identity.container_level >= 0 && identity.container_level <= 2 ? container_nodes_[identity.container_level].value(identity.container_key) : nullptr);
        return new_parent ? ItemToIndex(new_parent->compilation_artist_node_) : QModelIndex();
      }
      if (identity.container_level < 0 || identity.container_level > 2 || !container_nodes_[identity.container_level].contains(identity.container_key)) return QModelIndex();
      return ItemToIndex(container_nodes_[identity.container_level].value(identity.container_key));
    case CollectionItem::Type::Divider:
      if (!divider_nodes_.contains(identity.container_key)) return QModelIndex();
      return ItemToIndex(divider_nodes_.value(identity.container_key));
    default:
      return QModelIndex();
  }

}

void CollectionModel::DispatchUpdate(const CollectionModelUpdate &update) {

  switch (update.type) {
    case CollectionModelUpdate::Type::Reset:
      ResetInternal();
      break;
    case CollectionModelUpdate::Type::AddReAddOrUpdate:
      AddReAddOrUpdateSongsInternal(update.songs);
      break;
    case CollectionModelUpdate::Type::Add:
      AddSongsInternal(update.songs);
      break;
    case CollectionModelUpdate::Type::Update:
      UpdateSongsInternal(update.songs);
      break;
    case CollectionModelUpdate::Type::Remove:
      RemoveSongsInternal(update.songs);
      break;
  }

}

void CollectionModel::AddReAddOrUpdateSongsInternal(const SongList &songs) {

  if (loading_) return;

  SongList songs_added;
  SongList songs_removed;
  SongList songs_updated;

  for (const Song &new_song : songs) {
    // The collection only shows the available songs, like when it's loaded, but the statistics, rating and lyrics of unavailable songs can still change, for example when an unavailable song in a playlist is rated.
    // A song which was deleted from the collection while it was changed is not valid.
    if (!new_song.is_valid() || new_song.unavailable()) {
      if (song_nodes_.contains(new_song.id())) {
        songs_removed << song_nodes_.value(new_song.id())->metadata;
      }
      continue;
    }
    if (!song_nodes_.contains(new_song.id())) {
      songs_added << new_song;
      continue;
    }
    const Song old_song = song_nodes_.value(new_song.id())->metadata;
    bool container_key_changed = false;
    bool has_unique_album_identifier_1 = false;
    bool has_unique_album_identifier_2 = false;
    for (int i = 0; i < 3; ++i) {
      const GroupBy group_by = options_active_.group_by[i];
      if (group_by == GroupBy::None) break;
      if (options_active_.show_various_artists && IsArtistGroupBy(group_by) && (new_song.is_compilation() || old_song.is_compilation())) {
        has_unique_album_identifier_1 = true;
        has_unique_album_identifier_2 = true;
        if (new_song.is_compilation() != old_song.is_compilation()) {
          container_key_changed = true;
        }
      }
      else if (ContainerKey(group_by, new_song, has_unique_album_identifier_1) != ContainerKey(group_by, old_song, has_unique_album_identifier_2)) {
        container_key_changed = true;
      }
    }

    if (container_key_changed) {
      qLog(Debug) << "Container key for" << new_song.id() << new_song.PrettyTitleWithArtist() << "is changed, re-adding song.";
      songs_removed << old_song;
      songs_added << new_song;
    }
    else {
      qLog(Debug) << "Container key for" << new_song.id() << new_song.PrettyTitleWithArtist() << "is unchanged, only updating song metadata.";
      songs_updated << new_song;
    }
  }

  // Apply the derived changes now instead of re-queuing them.
  // Re-queuing appended them to the back of updates_, so when this ran inside a bulk transaction the surrounding layout-change transaction wrapped no tree mutation at all (an empty relayout) and the real work landed in a *second* transaction one tick later — wasting a relayout.
  // It also let those changes fall behind a queued Reset and be lost.
  // The old nodes of re-added songs (same id, new container) are taken first, so the songs aren't skipped, but only removed after the songs are added again.
  // Otherwise a container with only these songs, like an artist whose only album was renamed, would be removed and created again, and the view would collapse it and lose the selection.
  // The sort texts of the containers are updated after the songs are added again, a song with a changed container key is often added to the same container, it still has the sort text of the container.
  QSet<CollectionItem*> containers_from_songs;
  const QList<CollectionItem*> nodes_removed = TakeSongNodes(songs_removed, containers_from_songs);
  AddSongsInternal(songs_added);
  RemoveSongNodes(nodes_removed, containers_from_songs);
  UpdateSongsInternal(songs_updated);
  UpdateContainerSortTextsFromSongs(containers_from_songs);

}

void CollectionModel::AddSongsInternal(const SongList &songs) {

  if (loading_) return;

  // First pass: resolve the final container for every song, creating any intermediate container/compilation-artist nodes as needed.
  // Outside a bulk transaction those container creations emit their own beginInsertRows pair, but only when a new artist/album first appears (rare);
  // in bulk_mode_ they are suppressed and collapse into the surrounding layout change.
  QHash<CollectionItem*, SongList> songs_by_container;
  QList<CollectionItem*> insertion_order;
  for (const Song &song : songs) {

    if (song_nodes_.contains(song.id())) {
      qLog(Debug) << song.id() << song.title() << "already exists, skipping";
      continue;
    }

    filter_update_pending_ = true;

    // Before we can add each song we need to make sure the required container items already exist in the tree.
    // These depend on which "group by" settings the user has on the collection.
    // Eg. if the user grouped by artist and album, we would need to make sure nodes for the song's artist and album were already in the tree.

    CollectionItem *container = root_;
    QString container_key;
    bool has_unique_album_identifier = false;
    for (int i = 0; i < 3; ++i) {
      const GroupBy group_by = options_active_.group_by[i];
      if (group_by == GroupBy::None) break;
      if (options_active_.show_various_artists && IsArtistGroupBy(group_by) && song.is_compilation()) {
        has_unique_album_identifier = true;
        if (container->compilation_artist_node_ == nullptr) {
          CreateCompilationArtistNode(container);
        }
        container = container->compilation_artist_node_;
        container_key = container->container_key;
      }
      else {
        if (!container_key.isEmpty()) container_key.append(u'-');
        container_key.append(EscapedContainerKey(ContainerKey(group_by, song, has_unique_album_identifier)));
        if (container_nodes_[i].contains(container_key)) {
          container = container_nodes_[i].value(container_key);
        }
        else {
          container = CreateContainerItem(group_by, i, container_key, song, container);
        }
      }
    }
    if (!songs_by_container.contains(container)) insertion_order << container;
    songs_by_container[container] << song;
  }

  // Second pass: bulk-insert all songs belonging to the same container in a single beginInsertRows/endInsertRows pair.
  // Each pair triggers CollectionFilter::filterAcceptsRow re-evaluation across the proxy,
  // so collapsing thousands of per-song inserts into a per-container handful is what keeps the UI responsive on large metadata batches.
  for (CollectionItem *container : std::as_const(insertion_order)) {
    const SongList &container_songs = songs_by_container.value(container);
    const int first = static_cast<int>(container->children.count());
    const int last = first + static_cast<int>(container_songs.count()) - 1;

    if (!bulk_mode_) beginInsertRows(ItemToIndex(container), first, last);
    for (const Song &song : container_songs) {
      CollectionItem *item = new CollectionItem(CollectionItem::Type::Song, container);
      SetSongItemData(item, song);
      song_nodes_.insert(song.id(), item);
    }
    if (!bulk_mode_) endInsertRows();
  }

}

void CollectionModel::UpdateSongsInternal(const SongList &songs) {

  if (loading_) return;

  QList<CollectionItem*> album_parents;
  QSet<QString> song_cache_keys;
  QList<CollectionItem*> changed_containers;
  QSet<QString> previous_divider_keys;

  for (const Song &new_song : songs) {
    if (!song_nodes_.contains(new_song.id())) {
      qLog(Error) << "Song does not exist in model" << new_song.id() << new_song.PrettyTitleWithArtist();
      continue;
    }
    CollectionItem *item = song_nodes_.value(new_song.id());
    const Song old_song = item->metadata;
    const bool song_title_data_changed = IsSongTitleDataChanged(old_song, new_song);
    // A file with an embedded cover which was changed can have another embedded cover, like when it was replaced with a tag editor.
    const bool art_changed = !old_song.IsArtEqual(new_song) || (new_song.art_embedded() && old_song.mtime() != new_song.mtime());
    // The filter decides again if the song is shown when it's informed of the change.
    const bool filter_data_changed = old_song.rating() != new_song.rating() || old_song.ctime() != new_song.ctime() || old_song.artist() != new_song.artist() || old_song.album() != new_song.album() || old_song.title() != new_song.title() || old_song.unavailable() != new_song.unavailable();
    if (filter_data_changed) filter_update_pending_ = true;
    // The filter string can search other fields, like the play count or the genre, then the filter decides again if the song is shown when it's informed of the change.
    const bool filter_string_result_changed = filter_->FilterStringAccepts(old_song) != filter_->FilterStringAccepts(new_song);
    SetSongItemData(item, new_song);
    UpdateContainerSortTexts(item, old_song, changed_containers, previous_divider_keys);
    // The album thumbnail of a container is from another song when the album or disc of the song it's from changed.
    const QString old_album_icon_cache_key = AlbumIconPixmapCacheKey(backend_->source(), old_song);
    if (AlbumIconPixmapCacheKey(backend_->source(), new_song) != old_album_icon_cache_key) {
      for (CollectionItem *container = item->parent; container != root_; container = container->parent) {
        if (container->album_icon_cache_key == old_album_icon_cache_key) {
          UpdateAlbumIconCacheKeyFromSongs(container, changed_containers);
        }
      }
    }
    if (art_changed) {
      AddAlbumParents(item, album_parents);
      song_cache_keys << AlbumIconPixmapCacheKey(backend_->source(), old_song) << AlbumIconPixmapCacheKey(backend_->source(), new_song);
    }
    if (song_title_data_changed || filter_data_changed || filter_string_result_changed) {
      qLog(Debug) << "Song metadata and title for" << new_song.id() << new_song.PrettyTitleWithArtist() << "changed, informing model";
      const QModelIndex idx = ItemToIndex(item);
      if (!idx.isValid()) continue;
      if (!bulk_mode_) Q_EMIT dataChanged(idx, idx);
    }
    else {
      qLog(Debug) << "Song metadata for" << new_song.id() << new_song.PrettyTitleWithArtist() << "changed";
    }
  }

  ClearAlbumIcons(album_parents, song_cache_keys);

  // The containers are sorted again by the filter when it's informed of the change.
  if (!bulk_mode_) {
    for (CollectionItem *container : std::as_const(changed_containers)) {
      const QModelIndex idx = ItemToIndex(container);
      if (idx.isValid()) Q_EMIT dataChanged(idx, idx);
    }
  }
  RemoveUnusedDividers(previous_divider_keys);

}

void CollectionModel::UpdateContainerSortTexts(const CollectionItem *item, const Song &old_song, QList<CollectionItem*> &changed_containers, QSet<QString> &previous_divider_keys) {

  // The sort text and the divider of a container are from its songs, they can change while its key stays the same, like when the sort tags are changed.
  // Only when the sort text of the song changed, the songs of a container can have different sort texts, like when only some songs have a sort tag, then the container would be moved each time one of them is changed, like when it's played.
  const Song &song = item->metadata;
  for (CollectionItem *container = item->parent; container != root_; container = container->parent) {
    if (IsCompilationArtistNode(container)) continue;
    const GroupBy group_by = options_active_.group_by[container->container_level];
    QString sort_text = SortText(group_by, song, options_active_.sort_skip_articles_for_artists, options_active_.sort_skip_articles_for_albums, options_active_.use_sort_tags);
    if (sort_text == SortText(group_by, old_song, options_active_.sort_skip_articles_for_artists, options_active_.sort_skip_articles_for_albums, options_active_.use_sort_tags)) continue;
    QString divider_key;
    if (options_active_.show_dividers && container->container_level == 0) {
      divider_key = DividerKey(group_by, song, sort_text);
    }
    if (!divider_key.isEmpty()) {
      sort_text.prepend(divider_key + QLatin1Char(' '));
    }
    SetContainerSortText(container, sort_text, divider_key, changed_containers, previous_divider_keys);
  }

}

QString CollectionModel::ContainerSortText(const CollectionItem *container, const Song &song, QString &divider_key) const {

  const GroupBy group_by = options_active_.group_by[container->container_level];
  QString sort_text = SortText(group_by, song, options_active_.sort_skip_articles_for_artists, options_active_.sort_skip_articles_for_albums, options_active_.use_sort_tags);
  divider_key.clear();
  if (options_active_.show_dividers && container->container_level == 0) {
    divider_key = DividerKey(group_by, song, sort_text);
  }
  if (!divider_key.isEmpty()) {
    sort_text.prepend(divider_key + QLatin1Char(' '));
  }

  return sort_text;

}

void CollectionModel::SetContainerSortText(CollectionItem *container, const QString &sort_text, const QString &divider_key, QList<CollectionItem*> &changed_containers, QSet<QString> &previous_divider_keys) {

  if (sort_text == container->sort_text) return;

  if (divider_key != container->divider_key) {
    if (!divider_key.isEmpty() && !divider_nodes_.contains(divider_key)) {
      CreateDividerItem(divider_key, DividerDisplayText(options_active_.group_by[container->container_level], divider_key), root_);
    }
    if (!container->divider_key.isEmpty()) {
      previous_divider_keys << container->divider_key;
    }
    container->divider_key = divider_key;
    // The filter decides again which dividers are shown.
    filter_update_pending_ = true;
  }
  container->sort_text = sort_text;
  if (!changed_containers.contains(container)) {
    changed_containers << container;
  }

}

void CollectionModel::UpdateContainerSortTextFromSongs(CollectionItem *container, QList<CollectionItem*> &changed_containers, QSet<QString> &previous_divider_keys) {

  // The container keeps its sort text while one of its songs still has it, otherwise it's from the first song.
  QString first_sort_text;
  QString first_divider_key;
  bool has_song = false;
  QList<CollectionItem*> items = container->children;
  while (!items.isEmpty()) {
    const CollectionItem *item = items.takeFirst();
    if (item->type != CollectionItem::Type::Song) {
      items << item->children;
      continue;
    }
    QString divider_key;
    const QString sort_text = ContainerSortText(container, item->metadata, divider_key);
    if (sort_text == container->sort_text) return;
    if (!has_song) {
      first_sort_text = sort_text;
      first_divider_key = divider_key;
      has_song = true;
    }
  }

  if (has_song) {
    SetContainerSortText(container, first_sort_text, first_divider_key, changed_containers, previous_divider_keys);
  }

}

void CollectionModel::RemoveSongsInternal(const SongList &songs) {

  QSet<CollectionItem*> containers_from_songs;
  const QList<CollectionItem*> song_nodes = TakeSongNodes(songs, containers_from_songs);
  RemoveSongNodes(song_nodes, containers_from_songs);
  UpdateContainerSortTextsFromSongs(containers_from_songs);

}

// The nodes are still in the tree until RemoveSongNodes() is called with them.
QList<CollectionItem*> CollectionModel::TakeSongNodes(const SongList &songs, QSet<CollectionItem*> &containers_from_songs) {

  if (loading_) return QList<CollectionItem*>();

  QList<CollectionItem*> song_nodes;
  for (const Song &song : songs) {
    if (!song_nodes_.contains(song.id())) continue;
    filter_update_pending_ = true;
    CollectionItem *node = song_nodes_.take(song.id());
    song_nodes << node;
    // The sort text and the album thumbnail of a container are from the song it was created for, or the last song which changed it, when that song is removed they're from one of the other songs.
    const QString album_icon_cache_key = AlbumIconPixmapCacheKey(backend_->source(), node->metadata);
    for (CollectionItem *container = node->parent; container != root_; container = container->parent) {
      if (IsCompilationArtistNode(container)) continue;
      QString divider_key;
      if (ContainerSortText(container, node->metadata, divider_key) == container->sort_text || (!container->album_icon_cache_key.isEmpty() && container->album_icon_cache_key == album_icon_cache_key)) {
        containers_from_songs << container;
      }
    }
  }

  return song_nodes;

}

void CollectionModel::RemoveSongNodes(const QList<CollectionItem*> &song_nodes, QSet<CollectionItem*> &containers_from_songs) {

  // Group song nodes to remove by their parent.
  // Removing siblings one row at a time forces QSortFilterProxyModel to re-evaluate filterAcceptsRow on every endRemoveRows,
  // which dominates the cost when a collection filter is active and a streaming service emits a large metadata batch.
  // RemoveSiblingNodes() collapses contiguous rows under each parent into a single beginRemoveRows/endRemoveRows pair so the proxy refreshes once.
  QHash<CollectionItem*, QList<CollectionItem*>> nodes_by_parent;
  QSet<CollectionItem*> parents;
  for (CollectionItem *node : song_nodes) {
    nodes_by_parent[node->parent] << node;
    if (node->parent != root_) parents << node->parent;
  }

  for (auto it = nodes_by_parent.cbegin(); it != nodes_by_parent.cend(); ++it) {
    RemoveSiblingNodes(it.key(), it.value());
  }

  // Now delete empty parents
  QSet<QString> divider_keys;
  while (!parents.isEmpty()) {
    // Same grouping trick as above: collect empty parents by their parent so we can drop them in contiguous-row batches per grandparent.
    QHash<CollectionItem*, QList<CollectionItem*>> empty_by_grandparent;
    // Since we are going to remove elements from the container, we need a copy to iterate over.
    // If we iterate over the original, the behavior will be undefined.
    const QSet<CollectionItem*> parents_copy = parents;
    for (CollectionItem *node : parents_copy) {
      parents.remove(node);
      if (node->children.count() != 0) continue;

      // Consider its parent for the next round
      if (node->parent != root_) parents << node->parent;
      containers_from_songs.remove(node);

      // Maybe consider its divider node.
      // Use the key captured at creation: a container's own metadata is never populated, so recomputing DividerKey here would be wrong for group-bys that derive the key from song fields (e.g. year/samplerate), leaving the divider orphaned.
      if (node->container_level == 0 && !node->divider_key.isEmpty()) {
        divider_keys << node->divider_key;
      }

      // Special case the Various Artists node
      if (IsCompilationArtistNode(node)) {
        node->parent->compilation_artist_node_ = nullptr;
      }
      else if (container_nodes_[node->container_level].contains(node->container_key)) {
        container_nodes_[node->container_level].remove(node->container_key);
      }

      ClearItemPixmapCache(node);

      empty_by_grandparent[node->parent] << node;
    }

    for (auto it = empty_by_grandparent.cbegin(); it != empty_by_grandparent.cend(); ++it) {
      RemoveSiblingNodes(it.key(), it.value());
    }
  }

  RemoveUnusedDividers(divider_keys);

}

void CollectionModel::UpdateContainerSortTextsFromSongs(const QSet<CollectionItem*> &containers) {

  QList<CollectionItem*> changed_containers;
  QSet<QString> previous_divider_keys;
  for (CollectionItem *container : containers) {
    UpdateContainerSortTextFromSongs(container, changed_containers, previous_divider_keys);
    UpdateAlbumIconCacheKeyFromSongs(container, changed_containers);
  }
  // The containers are sorted again by the filter when it's informed of the change.
  if (!bulk_mode_) {
    for (CollectionItem *container : std::as_const(changed_containers)) {
      const QModelIndex idx = ItemToIndex(container);
      if (idx.isValid()) Q_EMIT dataChanged(idx, idx);
    }
  }

  RemoveUnusedDividers(previous_divider_keys);

}

void CollectionModel::UpdateAlbumIconCacheKeyFromSongs(CollectionItem *container, QList<CollectionItem*> &changed_containers) {

  if (container->album_icon_cache_key.isEmpty()) return;

  // The container keeps its album thumbnail while one of its songs is still of that album and disc, otherwise it's from the first song, so another disc's cover is not cached for the album and disc of the container.
  QString first_album_icon_cache_key;
  QList<CollectionItem*> items = container->children;
  while (!items.isEmpty()) {
    const CollectionItem *item = items.takeFirst();
    if (item->type != CollectionItem::Type::Song) {
      items << item->children;
      continue;
    }
    const QString album_icon_cache_key = AlbumIconPixmapCacheKey(backend_->source(), item->metadata);
    if (album_icon_cache_key == container->album_icon_cache_key) return;
    if (first_album_icon_cache_key.isEmpty()) {
      first_album_icon_cache_key = album_icon_cache_key;
    }
  }

  if (first_album_icon_cache_key.isEmpty()) return;

  container->album_icon_cache_key = first_album_icon_cache_key;
  if (!changed_containers.contains(container)) {
    changed_containers << container;
  }

}

void CollectionModel::RemoveUnusedDividers(const QSet<QString> &divider_keys) {

  // Delete empty dividers. Group contiguous rows so we still benefit when many dividers vanish at once (e.g. removing every "A"-prefix artist).
  QList<CollectionItem*> dead_dividers;
  for (const QString &divider_key : std::as_const(divider_keys)) {
    if (!divider_nodes_.contains(divider_key)) continue;

    // Look to see if there are any other items still under this divider
    if (std::any_of(container_nodes_[0].cbegin(), container_nodes_[0].cend(), [divider_key](CollectionItem *node) { return node->divider_key == divider_key; })) {
      continue;
    }

    dead_dividers << divider_nodes_.value(divider_key);
    divider_nodes_.remove(divider_key);
  }
  if (!dead_dividers.isEmpty()) {
    RemoveSiblingNodes(root_, dead_dividers);
  }

}

void CollectionModel::RemoveSiblingNodes(CollectionItem *parent, QList<CollectionItem*> nodes) {

  if (bulk_mode_) {
    // No rows are removed one range at a time in bulk mode, it ends with one layout change, so take all the nodes out in one pass and number the remaining rows once.
    // Renumbering after each range would go through all the rows after it for each range.
    const QSet<CollectionItem*> nodes_to_remove(nodes.begin(), nodes.end());
    QList<CollectionItem*> remaining_children;
    remaining_children.reserve(parent->children.count() - nodes_to_remove.count());
    for (CollectionItem *child : std::as_const(parent->children)) {
      if (nodes_to_remove.contains(child)) {
        delete child;
      }
      else {
        child->row = static_cast<int>(remaining_children.count());
        remaining_children << child;
      }
    }
    parent->children = remaining_children;
    return;
  }

  // Sort by row descending so each contiguous-range removal doesn't shift later ranges.
  std::sort(nodes.begin(), nodes.end(), [](CollectionItem *a, CollectionItem *b) {
    return a->row > b->row;
  });

  const QModelIndex parent_index = ItemToIndex(parent);

  int i = 0;
  while (i < nodes.count()) {
    const int top_row = nodes[i]->row;
    int run_count = 1;
    while (i + run_count < nodes.count() && nodes[i + run_count]->row == top_row - run_count) {
      ++run_count;
    }
    const int bottom_row = top_row - run_count + 1;

    // The rows after the range must be numbered right before endRemoveRows(), views and proxies can map their items while handling the removal.
    beginRemoveRows(parent_index, bottom_row, top_row);
    qDeleteAll(parent->children.cbegin() + bottom_row, parent->children.cbegin() + top_row + 1);
    parent->children.remove(bottom_row, run_count);
    for (int r = bottom_row; r < parent->children.count(); ++r) {
      parent->children[r]->row = r;
    }
    endRemoveRows();

    i += run_count;
  }

}

CollectionItem *CollectionModel::CreateContainerItem(const GroupBy group_by, const int container_level, const QString &container_key, const Song &song, CollectionItem *parent) {

  QString divider_key;
  if (options_active_.show_dividers && container_level == 0) {
    divider_key = DividerKey(group_by, song, SortText(group_by, song, options_active_.sort_skip_articles_for_artists, options_active_.sort_skip_articles_for_albums, options_active_.use_sort_tags));
    if (!divider_key.isEmpty()) {
      if (!divider_nodes_.contains(divider_key)) {
        CreateDividerItem(divider_key, DividerDisplayText(group_by, divider_key), parent);
      }
    }
  }

  if (!bulk_mode_) beginInsertRows(ItemToIndex(parent), static_cast<int>(parent->children.count()), static_cast<int>(parent->children.count()));

  CollectionItem *item = new CollectionItem(CollectionItem::Type::Container, parent);
  item->container_level = container_level;
  item->container_key = container_key;
  item->display_text = DisplayText(group_by, song);
  item->sort_text = SortText(group_by, song, options_active_.sort_skip_articles_for_artists, options_active_.sort_skip_articles_for_albums, options_active_.use_sort_tags);
  if (!divider_key.isEmpty()) {
    item->sort_text.prepend(divider_key + QLatin1Char(' '));
  }
  item->divider_key = divider_key;
  if (IsAlbumGroupBy(group_by)) {
    item->album_icon_cache_key = AlbumIconPixmapCacheKey(backend_->source(), song);
  }

  container_nodes_[container_level].insert(item->container_key, item);

  if (!bulk_mode_) endInsertRows();

  return item;

}

void CollectionModel::CreateDividerItem(const QString &divider_key, const QString &display_text, CollectionItem *parent) {

  if (!bulk_mode_) beginInsertRows(ItemToIndex(parent), static_cast<int>(parent->children.count()), static_cast<int>(parent->children.count()));

  CollectionItem *divider = new CollectionItem(CollectionItem::Type::Divider, root_);
  divider->container_key = divider_key;
  divider->display_text = display_text;
  divider->sort_text = divider_key + "  "_L1;
  divider_nodes_[divider_key] = divider;

  if (!bulk_mode_) endInsertRows();

}

void CollectionModel::SetSongItemData(CollectionItem *item, const Song &song) const {

  item->display_text = song.TitleWithCompilationArtist();
  item->sort_text = HasParentAlbumGroupBy(item->parent) ? SortTextForSong(song) : SortText(options_active_.use_sort_tags ? song.effective_titlesort() : song.title());
  item->metadata = song;

}

CollectionItem *CollectionModel::CreateCompilationArtistNode(CollectionItem *parent) {

  Q_ASSERT(parent->compilation_artist_node_ == nullptr);

  if (!bulk_mode_) beginInsertRows(ItemToIndex(parent), static_cast<int>(parent->children.count()), static_cast<int>(parent->children.count()));

  parent->compilation_artist_node_ = new CollectionItem(CollectionItem::Type::Container, parent);
  parent->compilation_artist_node_->compilation_artist_node_ = nullptr;
  if (parent != root_ && !parent->container_key.isEmpty()) parent->compilation_artist_node_->container_key.append(parent->container_key + u'-');
  parent->compilation_artist_node_->container_key.append(u'\\' + QLatin1String(kVariousArtists));
  parent->compilation_artist_node_->display_text = tr("Various artists");
  parent->compilation_artist_node_->sort_text = " various"_L1;
  parent->compilation_artist_node_->container_level = parent->container_level + 1;

  if (!bulk_mode_) endInsertRows();

  return parent->compilation_artist_node_;

}

void CollectionModel::LoadSongsFromSqlAsync() {

  QFuture<SongList> future = QtConcurrent::run(&CollectionModel::LoadSongsFromSql, backend_);
  QFutureWatcher<SongList> *watcher = new QFutureWatcher<SongList>(this);
  QObject::connect(watcher, &QFutureWatcher<SongList>::finished, this, &CollectionModel::LoadSongsFromSqlAsyncFinished);
  watcher->setFuture(future);

}

// Runs in a thread pool, so it doesn't use the model, which can be deleted while the songs are loaded.
SongList CollectionModel::LoadSongsFromSql(const SharedPtr<CollectionBackend> backend) {

  SongList songs;

  {
    QMutexLocker l(backend->db()->Mutex());
    QSqlDatabase db(backend->db()->Connect());
    CollectionQuery q(db, backend->songs_table());
    q.SetColumnSpec(u"%songs_table.ROWID, "_s + Song::kColumnSpec);
    if (q.Exec()) {
      while (q.Next()) {
        Song song;
        song.InitFromQuery(q, true);
        songs << song;
      }
    }
    else {
      backend->ReportErrors(q);
    }
  }

  // Close the connection of the thread pool thread.
  if (QThread::currentThread() != backend->thread()) {
    backend->db()->Close();
  }

  return songs;

}

void CollectionModel::LoadSongsFromSqlAsyncFinished() {

  QFutureWatcher<SongList> *watcher = static_cast<QFutureWatcher<SongList>*>(sender());
  const SongList songs = watcher->result();
  watcher->deleteLater();

  BeginReset();
  EndReset();

  loading_ = false;

  // When the options changed while loading, a reset is queued, which loads the songs again, so these songs are for the old options, for example without the duplicates filter.
  const bool reset_pending = std::any_of(updates_.cbegin(), updates_.cend(), [](const CollectionModelUpdate &update) { return update.type == CollectionModelUpdate::Type::Reset; });
  if (!reset_pending) {
    // Add the loaded songs before the updates queued while loading, so those are applied after them, otherwise a song removed while loading is added again by the loaded songs.
    QList<CollectionModelUpdate> load_updates;
    load_updates.reserve((songs.count() + 399LL) / 400LL);
    for (qint64 i = 0; i < songs.count(); i += 400LL) {
      load_updates << CollectionModelUpdate(CollectionModelUpdate::Type::Add, songs.mid(i, std::min(songs.count() - i, 400LL)));
    }
    for (qint64 i = load_updates.count() - 1; i >= 0; --i) {
      updates_.prepend(load_updates.at(i));
    }
  }

  if (!updates_.isEmpty() && !timer_update_->isActive()) {
    timer_update_->start();
  }

}

QString CollectionModel::AlbumIconPixmapCacheKey(const Song::Source source, const Song &song) {

  // The parts are percent encoded, so they're separated by the slashes.
  // Only the album and the disc are used, not the grouping, and the album artist of the songs of a compilation without an album artist is the artist of each song, so compilations have no album artist in the key.
  QStringList parts;
  parts.reserve(6);
  parts << Song::TextForSource(source) << (song.is_compilation() ? u"compilation"_s : u"album"_s);
  for (const QString &part : {song.is_compilation() ? QString() : song.effective_albumartist(), song.album(), song.album_id(), song.disc() > 0 ? QString::number(song.disc()) : QString()}) {
    parts << QString::fromLatin1(QUrl::toPercentEncoding(part));
  }
  return parts.join(QLatin1Char('/'));

}

QUrl CollectionModel::AlbumIconPixmapDiskCacheKey(const QString &cache_key) {

  return QUrl(QString::fromLatin1(QUrl::toPercentEncoding(cache_key)));

}

void CollectionModel::RemoveAlbumIconFromCache(const QString &cache_key) {

  if (cache_key.isEmpty()) return;

  QPixmapCache::remove(cache_key);
  pixmap_cache_keys_.remove(cache_key);
  if (use_disk_cache_ && icon_disk_cache_) icon_disk_cache_->remove(AlbumIconPixmapDiskCacheKey(cache_key));

  // A thumbnail being loaded is of the old cover, it's not cached, and the containers waiting for it load it again.
  for (QMap<quint64, PendingArt>::iterator it = pending_art_.begin(); it != pending_art_.end(); ++it) {
    if (it.value().cache_key == cache_key) {
      it.value().stale = true;
    }
  }

}

void CollectionModel::ClearItemPixmapCache(CollectionItem *item) {

  RemoveAlbumIconFromCache(item->album_icon_cache_key);

  // The item could be deleted, so it's no longer waiting for a thumbnail.
  for (QHash<QString, QList<CollectionItem*>>::iterator it = pending_cache_keys_.begin(); it != pending_cache_keys_.end(); ++it) {
    it.value().removeAll(item);
  }

}

void CollectionModel::AddAlbumParents(const CollectionItem *item, QList<CollectionItem*> &album_parents) const {

  for (CollectionItem *parent = item->parent; parent != root_; parent = parent->parent) {
    if (IsAlbumGroupBy(options_active_.group_by[parent->container_level]) && !album_parents.contains(parent)) {
      album_parents << parent;
    }
  }

}

void CollectionModel::ClearAlbumIcons(const QList<CollectionItem*> &album_parents, const QSet<QString> &song_cache_keys) {

  // The thumbnails of the songs are removed too, the album containers of other groupings can have the key of another song of the album.
  for (const QString &cache_key : song_cache_keys) {
    RemoveAlbumIconFromCache(cache_key);
  }

  for (CollectionItem *item : album_parents) {
    ClearItemPixmapCache(item);
    const QModelIndex idx = ItemToIndex(item);
    if (idx.isValid() && !bulk_mode_) {
      Q_EMIT dataChanged(idx, idx);
    }
  }

}

void CollectionModel::AlbumArtChanged(const SongList &songs) {

  // The songs still have the same cover when an embedded cover was replaced, or a cover file was overwritten, then the icons of their albums are not cleared when the songs are updated.
  QList<CollectionItem*> album_parents;
  QSet<QString> song_cache_keys;
  for (const Song &song : songs) {
    song_cache_keys << AlbumIconPixmapCacheKey(backend_->source(), song);
    const CollectionItem *item = song_nodes_.value(song.id());
    if (item) {
      AddAlbumParents(item, album_parents);
      song_cache_keys << AlbumIconPixmapCacheKey(backend_->source(), item->metadata);
    }
  }
  ClearAlbumIcons(album_parents, song_cache_keys);

}

QVariant CollectionModel::AlbumIcon(CollectionItem *item) {

  if (!albumcover_loader_ || !item) return NoCoverPixmap();

  // Check the cache for a pixmap we already loaded.
  // The thumbnails have the size for the device pixel ratio, a thumbnail for another device pixel ratio is loaded again and replaced, so there is only one thumbnail for each album, which is removed when the cover changes.
  const QString cache_key = item->album_icon_cache_key;
  if (cache_key.isEmpty()) return NoCoverPixmap();
  const qreal device_pixel_ratio = qGuiApp->devicePixelRatio();

  QPixmap cached_pixmap;
  if (QPixmapCache::find(cache_key, &cached_pixmap) && qFuzzyCompare(cached_pixmap.devicePixelRatio(), device_pixel_ratio)) {
    return cached_pixmap;
  }

  // Try to load it from the disk cache
  if (use_disk_cache_ && icon_disk_cache_) {
    ScopedPtr<QIODevice> disk_cache_img(icon_disk_cache_->data(AlbumIconPixmapDiskCacheKey(cache_key)));
    if (disk_cache_img) {
      QImage cached_image;
      // The device pixel ratio is not saved, so the size is compared.
      if (cached_image.load(&*disk_cache_img, "XPM") && cached_image.width() == static_cast<int>(kPrettyCoverSize * device_pixel_ratio)) {
        cached_image.setDevicePixelRatio(device_pixel_ratio);
        QPixmapCache::insert(cache_key, QPixmap::fromImage(cached_image));
        pixmap_cache_keys_.insert(cache_key);
        return QPixmap::fromImage(cached_image);
      }
    }
  }

  // Maybe we're loading a pixmap already?
  // The thumbnail is being loaded for another container with the same album, like another disc.
  if (pending_cache_keys_.contains(cache_key)) {
    QList<CollectionItem*> &waiting_items = pending_cache_keys_[cache_key];
    if (!waiting_items.contains(item)) waiting_items << item;
    return NoCoverPixmap();
  }

  // No art is cached and we're not loading it already.  Load art for the first song of the album of the thumbnail, a container can have songs of several albums, like when grouping by album only.
  const SongList songs = GetChildSongs(item);
  if (!songs.isEmpty()) {
    const SongList::const_iterator album_song = std::find_if(songs.cbegin(), songs.cend(), [this, &cache_key](const Song &song) { return AlbumIconPixmapCacheKey(backend_->source(), song) == cache_key; });
    AlbumCoverLoaderOptions cover_loader_options(AlbumCoverLoaderOptions::Option::ScaledImage | AlbumCoverLoaderOptions::Option::PadScaledImage);
    cover_loader_options.desired_scaled_size = QSize(kPrettyCoverSize, kPrettyCoverSize);
    cover_loader_options.device_pixel_ratio = device_pixel_ratio;
    cover_loader_options.types = cover_types_;
    const quint64 id = albumcover_loader_->LoadImageAsync(cover_loader_options, album_song == songs.cend() ? songs.first() : *album_song);
    pending_art_[id] = PendingArt{cache_key, false};
    pending_cache_keys_.insert(cache_key, QList<CollectionItem*>() << item);
  }

  return NoCoverPixmap();

}

// The placeholder is created again for another device pixel ratio, since a failed load cached with the placeholder for another device pixel ratio would be loaded again every time.
const QPixmap &CollectionModel::NoCoverPixmap() {

  const qreal device_pixel_ratio = qGuiApp->devicePixelRatio();
  if (qFuzzyCompare(pixmap_no_cover_device_pixel_ratio_, device_pixel_ratio)) return pixmap_no_cover_;
  pixmap_no_cover_device_pixel_ratio_ = device_pixel_ratio;

  const QIcon nocover = IconLoader::Load(u"cdcase"_s);
  if (!nocover.isNull()) {
    const QList<QSize> nocover_sizes = nocover.availableSizes();
    pixmap_no_cover_ = nocover_sizes.isEmpty() ? nocover.pixmap(QSize(kPrettyCoverSize, kPrettyCoverSize), device_pixel_ratio) : nocover.pixmap(nocover_sizes.last()).scaled(QSize(kPrettyCoverSize, kPrettyCoverSize) * device_pixel_ratio, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    pixmap_no_cover_.setDevicePixelRatio(device_pixel_ratio);
  }

  return pixmap_no_cover_;

}

void CollectionModel::AlbumCoverLoaded(const quint64 id, const AlbumCoverLoaderResult &result) {

  if (!pending_art_.contains(id)) return;

  const PendingArt pending_art = pending_art_.take(id);
  const QString &cache_key = pending_art.cache_key;
  const QList<CollectionItem*> items = pending_cache_keys_.take(cache_key);

  // The thumbnail of a cover which changed while it was loaded is not cached, the containers load it again when they're informed.
  if (pending_art.stale) {
    AlbumIconsLoaded(items);
    return;
  }

  // Insert this image in the cache.
  if (!result.success || result.image_scaled.isNull() || result.type == AlbumCoverLoaderResult::Type::Unset) {
    // Set the no_cover image so we don't continually try to load art.
    QPixmapCache::insert(cache_key, NoCoverPixmap());
    pixmap_cache_keys_.insert(cache_key);
  }
  else {
    QPixmap image_pixmap;
    image_pixmap = QPixmap::fromImage(result.image_scaled);
    QPixmapCache::insert(cache_key, image_pixmap);
    pixmap_cache_keys_.insert(cache_key);
  }

  // Save a valid cover in the disk cache, it replaces a thumbnail for another device pixel ratio.
  if (use_disk_cache_ && icon_disk_cache_ && result.success && !result.image_scaled.isNull()) {
    const QUrl disk_cache_key = AlbumIconPixmapDiskCacheKey(cache_key);
    icon_disk_cache_->remove(disk_cache_key);
    QNetworkCacheMetaData disk_cache_metadata;
    disk_cache_metadata.setSaveToDisk(true);
    disk_cache_metadata.setUrl(disk_cache_key);
    // Qt 6 now ignores any entry without headers, so add a fake header.
    disk_cache_metadata.setRawHeaders(QNetworkCacheMetaData::RawHeaderList() << qMakePair(QByteArray("collection-thumbnail"), cache_key.toUtf8()));
    QIODevice *device_iconcache = icon_disk_cache_->prepare(disk_cache_metadata);
    if (device_iconcache) {
      result.image_scaled.save(device_iconcache, "XPM");
      icon_disk_cache_->insert(device_iconcache);
    }
  }

  AlbumIconsLoaded(items);

}

void CollectionModel::AlbumIconsLoaded(const QList<CollectionItem*> &items) {

  for (CollectionItem *item : items) {
    const QModelIndex idx = ItemToIndex(item);
    if (idx.isValid()) Q_EMIT dataChanged(idx, idx);
  }

}

QString CollectionModel::DisplayText(const GroupBy group_by, const Song &song) {

  switch (group_by) {
    case GroupBy::AlbumArtist:
      return TextOrUnknown(song.effective_albumartist());
    case GroupBy::Artist:
      return TextOrUnknown(song.artist());
    case GroupBy::Album:
      return TextOrUnknown(song.album());
    case GroupBy::AlbumDisc:
      return PrettyAlbumDisc(song.album(), song.disc());
    case GroupBy::YearAlbum:
      return PrettyYearAlbum(song.year(), song.album());
    case GroupBy::YearAlbumDisc:
      return PrettyYearAlbumDisc(song.year(), song.album(), song.disc());
    case GroupBy::OriginalYearAlbum:
      return PrettyYearAlbum(song.effective_originalyear(), song.album());
    case GroupBy::OriginalYearAlbumDisc:
      return PrettyYearAlbumDisc(song.effective_originalyear(), song.album(), song.disc());
    case GroupBy::Disc:
      return PrettyDisc(std::max(0, song.disc()));
    case GroupBy::Year:
      return QString::number(std::max(0, song.year()));
    case GroupBy::OriginalYear:
      return QString::number(std::max(0, song.effective_originalyear()));
    case GroupBy::Genre:
      return TextOrUnknown(song.genre());
    case GroupBy::Composer:
      return TextOrUnknown(song.composer());
    case GroupBy::Performer:
      return TextOrUnknown(song.performer());
    case GroupBy::Grouping:
      return TextOrUnknown(song.grouping());
    case GroupBy::FileType:
      return song.TextForFiletype();
    case GroupBy::Format:
      return PrettyFormat(song);
    case GroupBy::Samplerate:
      return QString::number(std::max(0, song.samplerate()));
    case GroupBy::Bitdepth:
      return QString::number(std::max(0, song.bitdepth()));
    case GroupBy::Bitrate:
      return QString::number(std::max(0, song.bitrate()));
    case GroupBy::None:
    case GroupBy::GroupByCount:
      return song.TitleWithCompilationArtist();
  }

  return QString();

}

QString CollectionModel::TextOrUnknown(const QString &text) {

  if (text.isEmpty()) return tr("Unknown");
  return text;

}

QString CollectionModel::PrettyYearAlbum(const int year, const QString &album) {

  if (year <= 0) return TextOrUnknown(album);
  return QString::number(year) + " - "_L1 + TextOrUnknown(album);

}

QString CollectionModel::PrettyAlbumDisc(const QString &album, const int disc) {

  if (disc <= 0 || Song::AlbumContainsDisc(album)) return TextOrUnknown(album);
  return TextOrUnknown(album) + " - (Disc "_L1 + QString::number(disc) + ")"_L1;

}

QString CollectionModel::PrettyYearAlbumDisc(const int year, const QString &album, const int disc) {

  QString str;

  if (year <= 0) str = TextOrUnknown(album);
  else str = QString::number(year) + " - "_L1 + TextOrUnknown(album);

  if (!Song::AlbumContainsDisc(album) && disc > 0) str += " - (Disc "_L1 + QString::number(disc) + ")"_L1;

  return str;

}

QString CollectionModel::PrettyDisc(const int disc) {

  return "Disc "_L1 + QString::number(std::max(1, disc));

}

QString CollectionModel::PrettyFormat(const Song &song) {

  if (song.samplerate() <= 0) {
    return song.TextForFiletype();
  }

  if (song.bitdepth() <= 0) {
    return QStringLiteral("%1 (%2)").arg(song.TextForFiletype(), QString::number(song.samplerate() / 1000.0, 'G', 5));
  }

  return QStringLiteral("%1 (%2/%3)").arg(song.TextForFiletype(), QString::number(song.samplerate() / 1000.0, 'G', 5)).arg(song.bitdepth());

}

QString CollectionModel::SortText(const GroupBy group_by, const Song &song, const bool sort_skip_articles_for_artists, const bool sort_skip_articles_for_albums, const bool use_sort_tags) {

  switch (group_by) {
    case GroupBy::AlbumArtist:
      return SortTextForName(use_sort_tags ? song.effective_albumartistsort() : song.effective_albumartist(), sort_skip_articles_for_artists);
    case GroupBy::Artist:
      return SortTextForName(use_sort_tags ? song.effective_artistsort() : song.artist(), sort_skip_articles_for_artists);
    case GroupBy::Album:
      return SortTextForName(use_sort_tags ? song.effective_albumsort() : song.album(), sort_skip_articles_for_albums);
    case GroupBy::AlbumDisc:
      return SortTextForName(use_sort_tags ? song.effective_albumsort() : song.album(), sort_skip_articles_for_albums) + SortTextForNumber(std::max(0, song.disc()));
    case GroupBy::YearAlbum:
      return SortTextForYear(song.year()) + song.grouping() + SortTextForName(use_sort_tags ? song.effective_albumsort() : song.album(), sort_skip_articles_for_albums);
    case GroupBy::YearAlbumDisc:
      return SortTextForYear(song.year()) + SortTextForName(use_sort_tags ? song.effective_albumsort() : song.album(), sort_skip_articles_for_albums) + SortTextForNumber(std::max(0, song.disc()));
    case GroupBy::OriginalYearAlbum:
      return SortTextForYear(song.effective_originalyear()) + song.grouping() + SortTextForName(use_sort_tags ? song.effective_albumsort() : song.album(), sort_skip_articles_for_albums);
    case GroupBy::OriginalYearAlbumDisc:
      return SortTextForYear(song.effective_originalyear()) + SortTextForName(use_sort_tags ? song.effective_albumsort() : song.album(), sort_skip_articles_for_albums) + SortTextForNumber(std::max(0, song.disc()));
    case GroupBy::Disc:
      return SortTextForNumber(std::max(0, song.disc()));
    case GroupBy::Year:
      return SortTextForYear(song.year()) + QLatin1Char(' ');
    case GroupBy::OriginalYear:
      return SortTextForYear(song.effective_originalyear()) + QLatin1Char(' ');
    case GroupBy::Genre:
      return SortText(song.genre());
    case GroupBy::Composer:
      return SortTextForName(use_sort_tags ? song.effective_composersort() : song.composer(), sort_skip_articles_for_artists);
    case GroupBy::Performer:
      return SortTextForName(use_sort_tags ? song.effective_performersort() : song.performer(), sort_skip_articles_for_artists);
    case GroupBy::Grouping:
      return SortText(song.grouping());
    case GroupBy::FileType:
      return song.TextForFiletype();
    case GroupBy::Format:
      return SortTextForFormat(song);
    case GroupBy::Samplerate:
      return SortTextForAudioProperty(song.samplerate()) + QLatin1Char(' ');
    case GroupBy::Bitdepth:
      return SortTextForAudioProperty(song.bitdepth()) + QLatin1Char(' ');
    case GroupBy::Bitrate:
      return SortTextForAudioProperty(song.bitrate()) + QLatin1Char(' ');
    case GroupBy::None:
    case GroupBy::GroupByCount:
      break;
  }

  return QString();

}

QString CollectionModel::SortText(QString text) {

  if (text.isEmpty()) {
    text = " unknown"_L1;
  }
  else {
    text = text.toLower();
  }
  static const QRegularExpression regex_not_words(u"[^\\w ]"_s, QRegularExpression::UseUnicodePropertiesOption);
  text = text.remove(regex_not_words);

  return text;

}

QString CollectionModel::SortTextForName(const QString &name, const bool sort_skip_articles) {

  return sort_skip_articles ? SkipArticles(SortText(name)) : SortText(name);

}

QString CollectionModel::SortTextForNumber(const int number) {
  return QStringLiteral("%1").arg(number, 4, 10, QLatin1Char('0'));
}

QString CollectionModel::SortTextForSong(const Song &song) {

  QString ret = QString::number(std::max(0, song.disc()) * 1000 + std::max(0, song.track()));
  ret.prepend(QStringLiteral("0").repeated(6 - ret.length()));
  ret.append(song.url().toString());
  return ret;

}

QString CollectionModel::SortTextForYear(const int year) {

  const QString str = QString::number(std::max(year, 0));
  return QStringLiteral("0").repeated(std::max<qsizetype>(0, 4 - str.length())) + str;

}

QString CollectionModel::SortTextForAudioProperty(const int value) {

  // Sample rates have up to 7 digits and bitrates more than 3, the sort texts are compared as text, so they're padded to the 10 digits an int can have.
  return QStringLiteral("%1").arg(std::max(0, value), 10, 10, QLatin1Char('0'));

}

QString CollectionModel::SortTextForFormat(const Song &song) {

  // The bitdepth is only shown together with the samplerate, songs with the same text must have the same sort text.
  const int samplerate = std::max(0, song.samplerate());
  const int bitdepth = samplerate == 0 ? 0 : song.bitdepth();

  return song.TextForFiletype() + QLatin1Char(' ') + SortTextForAudioProperty(samplerate) + QLatin1Char(' ') + SortTextForAudioProperty(bitdepth);

}

QString CollectionModel::SkipArticles(QString name) {

  for (const QString &i : Song::kArticles) {
    if (name.startsWith(i)) {
      qint64 ilen = i.length();
      name = name.right(name.length() - ilen) + ", "_L1 + i.left(ilen - 1);
      break;
    }
  }

  return name;

}

bool CollectionModel::IsSongTitleDataChanged(const Song &song1, const Song &song2) {

  // The title is shown with the artist when the song is a compilation, also when it was detected or set in Strawberry, not only by the tag.
  return song1.url() != song2.url() ||
         song1.track() != song2.track() ||
         song1.disc() != song2.disc() ||
         song1.titlesort() != song2.titlesort() ||
         song1.TitleWithCompilationArtist() != song2.TitleWithCompilationArtist() ||
         song1.is_explicit() != song2.is_explicit();

}

QString CollectionModel::EscapedContainerKey(const QString &key) {

  // The keys of the levels of a container are joined with a dash, so the dashes in them are escaped, otherwise "A-B" and "C" would have the same key as "A" and "B-C".
  QString escaped_key = key;
  escaped_key.replace(u'\\', "\\\\"_L1);
  escaped_key.replace(u'-', "\\-"_L1);
  return escaped_key;

}

QString CollectionModel::ContainerKey(const GroupBy group_by, const Song &song, bool &has_unique_album_identifier) const {

  QString key;
  QStringList album_key_parts;

  switch (group_by) {
    case GroupBy::AlbumArtist:
      key = TextOrUnknown(song.effective_albumartist());
      has_unique_album_identifier = true;
      break;
    case GroupBy::Artist:
      key = TextOrUnknown(song.artist());
      has_unique_album_identifier = true;
      break;
    case GroupBy::Album:
      album_key_parts << TextOrUnknown(song.album());
      break;
    case GroupBy::AlbumDisc:
      album_key_parts << TextOrUnknown(song.album()) << SortTextForNumber(song.disc());
      break;
    case GroupBy::YearAlbum:
      album_key_parts << SortTextForYear(song.year()) << TextOrUnknown(song.album());
      break;
    case GroupBy::YearAlbumDisc:
      album_key_parts << SortTextForYear(song.year()) << TextOrUnknown(song.album()) << SortTextForNumber(song.disc());
      break;
    case GroupBy::OriginalYearAlbum:
      album_key_parts << SortTextForYear(song.effective_originalyear()) << TextOrUnknown(song.album());
      break;
    case GroupBy::OriginalYearAlbumDisc:
      album_key_parts << SortTextForYear(song.effective_originalyear()) << TextOrUnknown(song.album()) << SortTextForNumber(song.disc());
      break;
    case GroupBy::Disc:
      key = PrettyDisc(song.disc());
      break;
    case GroupBy::Year:
      key = SortTextForYear(song.year());
      break;
    case GroupBy::OriginalYear:
      key = SortTextForYear(song.effective_originalyear());
      break;
    case GroupBy::Genre:
      key = TextOrUnknown(song.genre());
      break;
    case GroupBy::Composer:
      key = TextOrUnknown(song.composer());
      has_unique_album_identifier = true;
      break;
    case GroupBy::Performer:
      key = TextOrUnknown(song.performer());
      has_unique_album_identifier = true;
      break;
    case GroupBy::Grouping:
      key = TextOrUnknown(song.grouping());
      break;
    case GroupBy::FileType:
      key = song.TextForFiletype();
      break;
    case GroupBy::Samplerate:
      key = QString::number(std::max(0, song.samplerate()));
      break;
    case GroupBy::Bitdepth:
      key = QString::number(std::max(0, song.bitdepth()));
      break;
    case GroupBy::Bitrate:
      key = QString::number(std::max(0, song.bitrate()));
      break;
    case GroupBy::Format:
      key = PrettyFormat(song);
      break;
    case GroupBy::None:
      qLog(Error) << "GroupBy::None";
      break;
    case GroupBy::GroupByCount:
      qLog(Error) << "GroupBy::GroupByCount";
      break;
  }

  if (IsAlbumGroupBy(group_by)) {
    album_key_parts << song.album_id() << (options_active_.separate_albums_by_grouping ? song.grouping() : QString());
    // Make sure we distinguish albums by different artists if the parent group by is not including artist.
    if (!has_unique_album_identifier && !song.is_compilation() && !song.effective_albumartist().isEmpty()) {
      album_key_parts.prepend(song.effective_albumartist());
      has_unique_album_identifier = true;
    }
    for (QString &album_key_part : album_key_parts) {
      album_key_part = EscapedContainerKey(album_key_part);
    }
    key = album_key_parts.join(u'-');
  }

  return key;

}

// Characters outside the basic multilingual plane, like some Chinese characters, are two QChars.
char32_t CollectionModel::FirstCodePoint(const QString &text) {

  if (text.isEmpty()) return 0;

  if (text.length() > 1 && text[0].isHighSurrogate() && text[1].isLowSurrogate()) {
    return QChar::surrogateToUcs4(text[0], text[1]);
  }

  return text[0].unicode();

}

QString CollectionModel::DividerKey(const GroupBy group_by, const Song &song, const QString &sort_text) {

  // Items which are to be grouped under the same divider must produce the same divider key.
  // This will only get called for top-level items.

  if (sort_text.isEmpty()) return QString();

  switch (group_by) {
    case GroupBy::AlbumArtist:
    case GroupBy::Artist:
    case GroupBy::Album:
    case GroupBy::AlbumDisc:
    case GroupBy::Composer:
    case GroupBy::Performer:
    case GroupBy::Grouping:
    case GroupBy::Disc:
    case GroupBy::Genre:
    case GroupBy::Format:
    case GroupBy::FileType: {
      char32_t c = FirstCodePoint(sort_text);
      if (QChar::isDigit(c)) return u"0"_s;
      if (c == U' ') return QString();
      if (QChar::decompositionTag(c) != QChar::NoDecomposition) {
        // The decomposition can start with a space or a parenthesis, like for some Arabic characters and numbers in parentheses, so use the first letter or number, or the character itself if there is none.
        const QList<uint> decomposition = QChar::decomposition(c).toUcs4();
        const QList<uint>::const_iterator it = std::find_if(decomposition.cbegin(), decomposition.cend(), [](const uint i) { return QChar::isLetterOrNumber(i); });
        if (it != decomposition.cend()) {
          // Letters like the mathematical letters have no lowercase, but they can be decomposed to an uppercase letter.
          c = QChar::toLower(static_cast<char32_t>(*it));
        }
        // Numbers like superscripts aren't digits, but they can be decomposed to one.
        if (QChar::isDigit(c)) return u"0"_s;
      }
      return QString::fromUcs4(&c, 1);
    }
    case GroupBy::Year:
    case GroupBy::OriginalYear:
      return SortTextForNumber(sort_text.toInt() / 10 * 10);
    // Unknown values are -1, they're under the divider for unknown values, like in the container keys.
    case GroupBy::YearAlbum:
    case GroupBy::YearAlbumDisc:
      return SortTextForNumber(std::max(0, song.year()));
    case GroupBy::OriginalYearAlbum:
    case GroupBy::OriginalYearAlbumDisc:
      return SortTextForNumber(std::max(0, song.effective_originalyear()));
    case GroupBy::Samplerate:
      return SortTextForAudioProperty(song.samplerate());
    case GroupBy::Bitdepth:
      return SortTextForAudioProperty(song.bitdepth());
    case GroupBy::Bitrate:
      return SortTextForAudioProperty(song.bitrate());
    case GroupBy::None:
    case GroupBy::GroupByCount:
      return QString();
  }

  qLog(Error) << "Unknown GroupBy" << group_by << "for item" << sort_text;

  return QString();

}

QString CollectionModel::DividerDisplayText(const GroupBy group_by, const QString &key) {

  // Pretty display text for the dividers.

  switch (group_by) {
    case GroupBy::AlbumArtist:
    case GroupBy::Artist:
    case GroupBy::Album:
    case GroupBy::AlbumDisc:
    case GroupBy::Composer:
    case GroupBy::Performer:
    case GroupBy::Disc:
    case GroupBy::Grouping:
    case GroupBy::Genre:
    case GroupBy::FileType:
    case GroupBy::Format:
      if (key == "0"_L1) return u"0-9"_s;
      return key.toUpper();

    case GroupBy::YearAlbum:
    case GroupBy::YearAlbumDisc:
    case GroupBy::OriginalYearAlbum:
    case GroupBy::OriginalYearAlbumDisc:
      if (key == "0000"_L1) return tr("Unknown");
      return key.toUpper();

    case GroupBy::Year:
    case GroupBy::OriginalYear:
      if (key == "0000"_L1) return tr("Unknown");
      return QString::number(key.toInt());  // To remove leading 0s

    case GroupBy::Samplerate:
    case GroupBy::Bitdepth:
    case GroupBy::Bitrate:
      if (key.toInt() == 0) return tr("Unknown");
      return QString::number(key.toInt());  // To remove leading 0s

    case GroupBy::None:
    case GroupBy::GroupByCount:
      break;
  }

  qLog(Error) << "Unknown GroupBy" << group_by << "for divider key" << key;

  return QString();

}

bool CollectionModel::CompareItems(CollectionItem *a, CollectionItem *b) const {

  QVariant left = data(a, CollectionModel::Role_SortText);
  QVariant right = data(b, CollectionModel::Role_SortText);

  if (left.metaType().id() == QMetaType::Int) {
    return left.toInt() < right.toInt();
  }

  // Locale-aware like CollectionFilter, so the songs are in the same order as in the collection tree.
  return QString::localeAwareCompare(left.toString(), right.toString()) < 0;

}

bool CollectionModel::HasParentAlbumGroupBy(CollectionItem *item) const {

  while (item && item != root_) {
    if (item->container_level >= 0 && item->container_level <= 2 && IsAlbumGroupBy(options_active_.group_by[item->container_level])) {
      return true;
    }
    item = item->parent;
  }

  return false;

}

qint64 CollectionModel::MaximumCacheSize(const Settings &s, const char *size_id, const char *size_unit_id, const qint64 cache_size_default) {

  qint64 size = s.value(size_id, cache_size_default).toInt();
  int unit = s.value(size_unit_id, static_cast<int>(CollectionSettings::kDefaultSettingsCacheSizeUnit)).toInt() + 1;

  do {
    size *= 1024;
    unit -= 1;
  } while (unit > 0);

  return size;

}

void CollectionModel::GetChildSongs(CollectionItem *item, SongList &songs, QSet<int> &song_ids, QList<QUrl> &urls) const {

  switch (item->type) {
    case CollectionItem::Type::Container: {
      QList<CollectionItem*> children = item->children;
      // Stable like CollectionFilter, items with the same sort text keep their order.
      std::stable_sort(children.begin(), children.end(), std::bind(&CollectionModel::CompareItems, this, std::placeholders::_1, std::placeholders::_2));
      for (CollectionItem *child : children) {
        GetChildSongs(child, songs, song_ids, urls);
      }
      break;
    }

    case CollectionItem::Type::Song:
      if (!song_ids.contains(item->metadata.id())) {
        urls << item->metadata.url();
        songs << item->metadata;
        song_ids << item->metadata.id();
      }
      break;

    default:
      break;
  }

}

SongList CollectionModel::GetChildSongs(const QList<CollectionItem*> items) const {

  SongList songs;
  QSet<int> song_ids;
  QList<QUrl> urls;
  for (CollectionItem *item : items) {
    GetChildSongs(item, songs, song_ids, urls);
  }

  return songs;

}

SongList CollectionModel::GetChildSongs(CollectionItem *item) const {
  return GetChildSongs(QList<CollectionItem*>() << item);
}

SongList CollectionModel::GetChildSongs(const QModelIndexList &indexes) const {

  SongList songs;
  QSet<int> song_ids;
  QList<QUrl> urls;
  for (const QModelIndex &idx : indexes) {
    GetChildSongs(IndexToItem(idx), songs, song_ids, urls);
  }

  return songs;

}

SongList CollectionModel::GetChildSongs(const QModelIndex &idx) const {
  return GetChildSongs(QModelIndexList() << idx);
}

const CollectionModel::GroupBy &CollectionModel::Grouping::operator[](const int i) const {

  switch (i) {
    case 0: return first;
    case 1: return second;
    case 2: return third;
    default: break;
  }
  qLog(Error) << "CollectionModel::Grouping[] index out of range" << i;
  return first;

}

CollectionModel::GroupBy &CollectionModel::Grouping::operator[](const int i) {

  switch (i) {
    case 0: return first;
    case 1: return second;
    case 2: return third;
    default: break;
  }
  qLog(Error) << "CollectionModel::Grouping[] index out of range" << i;

  return first;

}

void CollectionModel::TotalSongCountUpdatedSlot(const int count) {

  total_song_count_ = count;
  Q_EMIT TotalSongCountUpdated(count);

}

void CollectionModel::TotalArtistCountUpdatedSlot(const int count) {

  total_artist_count_ = count;
  Q_EMIT TotalArtistCountUpdated(count);

}

void CollectionModel::TotalAlbumCountUpdatedSlot(const int count) {

  total_album_count_ = count;
  Q_EMIT TotalAlbumCountUpdated(count);

}

void CollectionModel::ClearIconDiskCache() {

  if (icon_disk_cache_) icon_disk_cache_->clear();

  for (const QString &cache_key : std::as_const(pixmap_cache_keys_)) {
    QPixmapCache::remove(cache_key);
  }
  pixmap_cache_keys_.clear();

  // The thumbnails being loaded are not cached, the containers waiting for them load them again.
  for (QMap<quint64, PendingArt>::iterator it = pending_art_.begin(); it != pending_art_.end(); ++it) {
    it.value().stale = true;
  }

  if (bulk_mode_) return;

  for (const QMap<QString, CollectionItem*> &containers : container_nodes_) {
    for (CollectionItem *container : containers) {
      if (container->album_icon_cache_key.isEmpty()) continue;
      const QModelIndex idx = ItemToIndex(container);
      if (idx.isValid()) Q_EMIT dataChanged(idx, idx);
    }
  }

}

QDataStream &operator<<(QDataStream &s, const CollectionModel::Grouping g) {
  s << static_cast<quint32>(g.first) << static_cast<quint32>(g.second) << static_cast<quint32>(g.third);
  return s;
}

QDataStream &operator>>(QDataStream &s, CollectionModel::Grouping &g) {

  quint32 buf = 0;
  s >> buf;
  g.first = static_cast<CollectionModel::GroupBy>(buf);
  s >> buf;
  g.second = static_cast<CollectionModel::GroupBy>(buf);
  s >> buf;
  g.third = static_cast<CollectionModel::GroupBy>(buf);
  return s;

}
