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

#include <cmath>
#include <algorithm>

#include <QApplication>
#include <QObject>
#include <QWidget>
#include <QAbstractItemView>
#include <QAbstractProxyModel>
#include <QItemSelectionModel>
#include <QTreeView>
#include <QHeaderView>
#include <QClipboard>
#include <QKeySequence>
#include <QMimeData>
#include <QMetaType>
#include <QList>
#include <QSet>
#include <QSize>
#include <QTimeLine>
#include <QTimer>
#include <QVariant>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QImage>
#include <QPixmap>
#include <QPainter>
#include <QPalette>
#include <QColor>
#include <QBrush>
#include <QPen>
#include <QPoint>
#include <QRect>
#include <QRegion>
#include <QStyleOptionViewItem>
#include <QLinearGradient>
#include <QScrollBar>
#include <QtEvents>
#include <QDrag>
#include <QScopedValueRollback>
#include <QSignalBlocker>

#include "includes/qt_blurimage.h"
#include "core/song.h"
#include "core/player.h"
#include "settings/settings.h"
#include "playlistmanager.h"
#include "playlist.h"
#include "playlistdelegatebase.h"
#include "lengthitemdelegate.h"
#include "sizeitemdelegate.h"
#include "dateitemdelegate.h"
#include "lastplayeditemdelegate.h"
#include "filetypeitemdelegate.h"
#include "textitemdelegate.h"
#include "tagcompletionitemdelegate.h"
#include "nativeseparatorsdelegate.h"
#include "songsourcedelegate.h"
#include "ratingitemdelegate.h"
#include "ebur128loudnesslufsitemdelegate.h"
#include "ebur128loudnessrangeluitemdelegate.h"
#include "playlistheader.h"
#include "playlistview.h"
#include "playlistfilter.h"
#include "playlistproxystyle.h"
#include "covermanager/currentalbumcoverloader.h"
#include "covermanager/albumcoverloaderresult.h"
#include "constants/appearancesettings.h"
#include "constants/playlistsettings.h"
#include "dynamicplaylistcontrols.h"

#ifdef HAVE_MOODBAR
#  include "moodbar/moodbaritemdelegate.h"
#endif

using namespace Qt::Literals::StringLiterals;

namespace {
constexpr int kGlowIntensitySteps = 24;
constexpr int kAutoscrollGraceTimeout = 30;  // seconds
constexpr int kDropIndicatorWidth = 2;
constexpr int kDropIndicatorGradientWidth = 5;
constexpr int kHeaderStateVersion = 2;
}  // namespace

PlaylistView::PlaylistView(QWidget *parent)
    : QTreeView(parent),
      style_(new PlaylistProxyStyle(QApplication::style()->name())),
      playlist_(nullptr),
      header_(new PlaylistHeader(Qt::Horizontal, this, this)),
      background_image_type_(AppearanceSettings::BackgroundImageType::Default),
      background_image_position_(AppearanceSettings::BackgroundImagePosition::BottomRight),
      background_image_maxsize_(0),
      background_image_stretch_(false),
      background_image_do_not_cut_(true),
      background_image_keep_aspect_ratio_(true),
      blur_radius_(AppearanceSettings::kDefaultBackgroundImageBlurRadius),
      opacity_level_(AppearanceSettings::kDefaultBackgroundImageOpacityLevel),
      background_initialized_(false),
      set_initial_header_layout_(false),
      header_state_loaded_(false),
      header_state_restored_(false),
      read_only_settings_(false),
      previous_background_image_opacity_(0.0),
      fade_animation_(new QTimeLine(1000, this)),
      force_background_redraw_(false),
      last_height_(-1),
      last_width_(-1),
      current_background_image_x_(0),
      current_background_image_y_(0),
      previous_background_image_x_(0),
      previous_background_image_y_(0),
      bars_enabled_(true),
      glow_enabled_(true),
      select_track_(false),
      currently_glowing_(false),
      glow_intensity_step_(0),
      inhibit_autoscroll_timer_(new QTimer(this)),
      inhibit_autoscroll_(false),
      currently_autoscrolling_(false),
      auto_scroll_before_removal_(true),
      row_height_(-1),
      currenttrack_play_(u":/pictures/currenttrack_play.png"_s),
      currenttrack_pause_(u":/pictures/currenttrack_pause.png"_s),
      cached_current_row_row_(-1),
      cached_current_row_state_(QStyle::State_None),
      cached_current_row_focus_column_(-1),
      drop_indicator_row_(-1),
      drag_over_(false),
      column_alignment_(DefaultColumnAlignment()),
      rating_locked_(false),
      filter_shown_(true),
      committing_edit_(false),
      inserting_playlist_rows_(false),
      dynamic_controls_(new DynamicPlaylistControls(this)),
      rating_delegate_(nullptr) {

  setHeader(header_);
  header_->setSectionsMovable(true);
  header_->setFirstSectionMovable(true);
  // Lets clicking a sorted column cycle through to "unsorted" (clearing the indicator) instead of only toggling ascending/descending forever. Playlist::sort() doesn't restore the pre-sort order for this - it just stops tracking the playlist as sorted.
  header_->setSortIndicatorClearable(true);
  header_->setSortIndicator(-1, Qt::AscendingOrder);

  setStyle(style_);
  setMouseTracking(true);
  setAlternatingRowColors(true);
  setAttribute(Qt::WA_MacShowFocusRect, false);
#ifdef Q_OS_MACOS
  setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
#endif

  QObject::connect(header_, &PlaylistHeader::sectionResized, this, &PlaylistView::HeaderSectionResized);
  QObject::connect(header_, &PlaylistHeader::sectionMoved, this, &PlaylistView::SetHeaderState);
  QObject::connect(header_, &PlaylistHeader::sortIndicatorChanged, this, &PlaylistView::SetHeaderState);
  QObject::connect(header_, &PlaylistHeader::SectionVisibilityChanged, this, &PlaylistView::SetHeaderState);

  QObject::connect(header_, &PlaylistHeader::sectionResized, this, &PlaylistView::InvalidateCachedCurrentPixmap);
  QObject::connect(header_, &PlaylistHeader::sectionMoved, this, &PlaylistView::InvalidateCachedCurrentPixmap);
  QObject::connect(header_, &PlaylistHeader::SectionVisibilityChanged, this, &PlaylistView::InvalidateCachedCurrentPixmap);
  QObject::connect(header_, &PlaylistHeader::StretchEnabledChanged, this, &PlaylistView::StretchChanged);

  QObject::connect(header_, &PlaylistHeader::SectionRatingLockStatusChanged, this, &PlaylistView::SetRatingLockStatus);
  QObject::connect(header_, &PlaylistHeader::MouseEntered, this, &PlaylistView::RatingHoverOut);

  inhibit_autoscroll_timer_->setInterval(kAutoscrollGraceTimeout * 1000);
  inhibit_autoscroll_timer_->setSingleShot(true);
  QObject::connect(inhibit_autoscroll_timer_, &QTimer::timeout, this, &PlaylistView::InhibitAutoscrollTimeout);

  horizontalScrollBar()->installEventFilter(this);
  verticalScrollBar()->installEventFilter(this);

  dynamic_controls_->hide();

  // For fading
  QObject::connect(fade_animation_, &QTimeLine::valueChanged, this, &PlaylistView::FadePreviousBackgroundImage);
  fade_animation_->setDirection(QTimeLine::Direction::Backward);  // 1.0 -> 0.0

}

PlaylistView::~PlaylistView() {
  style_->deleteLater();
}

void PlaylistView::Init(const SharedPtr<Player> player,
                        const SharedPtr<PlaylistManager> playlist_manager,
                        const SharedPtr<CollectionBackend> collection_backend,
#ifdef HAVE_MOODBAR
                        const SharedPtr<MoodbarLoader> moodbar_loader,
#endif
                        const SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader) {

  player_ = player;
  playlist_manager_ = playlist_manager;
  collection_backend_ = collection_backend;
  current_albumcover_loader_ = current_albumcover_loader;

#ifdef HAVE_MOODBAR
  moodbar_loader_ = moodbar_loader;
#endif

  SetItemDelegates();

  QObject::connect(&*playlist_manager, &PlaylistManager::CurrentSongChanged, this, &PlaylistView::SongChanged);
  QObject::connect(&*current_albumcover_loader_, &CurrentAlbumCoverLoader::AlbumCoverLoaded, this, &PlaylistView::AlbumCoverLoaded);
  QObject::connect(&*player, &Player::Playing, this, &PlaylistView::StartGlowing);
  QObject::connect(&*player, &Player::Paused, this, &PlaylistView::StopGlowing);
  QObject::connect(&*player, &Player::Stopped, this, &PlaylistView::Stopped);

}

void PlaylistView::SetItemDelegates() {

  setItemDelegate(new PlaylistDelegateBase(this));

  setItemDelegateForColumn(static_cast<int>(Playlist::Column::Title), new TextItemDelegate(this));
  setItemDelegateForColumn(static_cast<int>(Playlist::Column::TitleSort), new TagCompletionItemDelegate(this, collection_backend_, Playlist::Column::TitleSort));
  setItemDelegateForColumn(static_cast<int>(Playlist::Column::Album), new TagCompletionItemDelegate(this, collection_backend_, Playlist::Column::Album));
  setItemDelegateForColumn(static_cast<int>(Playlist::Column::AlbumSort), new TagCompletionItemDelegate(this, collection_backend_, Playlist::Column::AlbumSort));
  setItemDelegateForColumn(static_cast<int>(Playlist::Column::Artist), new TagCompletionItemDelegate(this, collection_backend_, Playlist::Column::Artist));
  setItemDelegateForColumn(static_cast<int>(Playlist::Column::ArtistSort), new TagCompletionItemDelegate(this, collection_backend_, Playlist::Column::ArtistSort));
  setItemDelegateForColumn(static_cast<int>(Playlist::Column::AlbumArtist), new TagCompletionItemDelegate(this, collection_backend_, Playlist::Column::AlbumArtist));
  setItemDelegateForColumn(static_cast<int>(Playlist::Column::AlbumArtistSort), new TagCompletionItemDelegate(this, collection_backend_, Playlist::Column::AlbumArtistSort));
  setItemDelegateForColumn(static_cast<int>(Playlist::Column::Genre), new TagCompletionItemDelegate(this, collection_backend_, Playlist::Column::Genre));
  setItemDelegateForColumn(static_cast<int>(Playlist::Column::Composer), new TagCompletionItemDelegate(this, collection_backend_, Playlist::Column::Composer));
  setItemDelegateForColumn(static_cast<int>(Playlist::Column::ComposerSort), new TagCompletionItemDelegate(this, collection_backend_, Playlist::Column::ComposerSort));
  setItemDelegateForColumn(static_cast<int>(Playlist::Column::Performer), new TagCompletionItemDelegate(this, collection_backend_, Playlist::Column::Performer));
  setItemDelegateForColumn(static_cast<int>(Playlist::Column::PerformerSort), new TagCompletionItemDelegate(this, collection_backend_, Playlist::Column::PerformerSort));
  setItemDelegateForColumn(static_cast<int>(Playlist::Column::Grouping), new TagCompletionItemDelegate(this, collection_backend_, Playlist::Column::Grouping));
  setItemDelegateForColumn(static_cast<int>(Playlist::Column::Length), new LengthItemDelegate(this));
  setItemDelegateForColumn(static_cast<int>(Playlist::Column::Filesize), new SizeItemDelegate(this));
  setItemDelegateForColumn(static_cast<int>(Playlist::Column::Filetype), new FileTypeItemDelegate(this));
  setItemDelegateForColumn(static_cast<int>(Playlist::Column::DateCreated), new DateItemDelegate(this));
  setItemDelegateForColumn(static_cast<int>(Playlist::Column::DateModified), new DateItemDelegate(this));

  setItemDelegateForColumn(static_cast<int>(Playlist::Column::Samplerate), new PlaylistDelegateBase(this, tr("Hz")));
  setItemDelegateForColumn(static_cast<int>(Playlist::Column::Bitdepth), new PlaylistDelegateBase(this, tr("Bit")));
  setItemDelegateForColumn(static_cast<int>(Playlist::Column::Bitrate), new PlaylistDelegateBase(this, tr("kbps")));

  setItemDelegateForColumn(static_cast<int>(Playlist::Column::URL), new NativeSeparatorsDelegate(this));
  setItemDelegateForColumn(static_cast<int>(Playlist::Column::LastPlayed), new LastPlayedItemDelegate(this));

  setItemDelegateForColumn(static_cast<int>(Playlist::Column::Source), new SongSourceDelegate(this));

#ifdef HAVE_MOODBAR
  if (moodbar_loader_) {
    setItemDelegateForColumn(static_cast<int>(Playlist::Column::Moodbar), new MoodbarItemDelegate(moodbar_loader_, this, this));
  }
#endif

  rating_delegate_ = new RatingItemDelegate(this);
  setItemDelegateForColumn(static_cast<int>(Playlist::Column::Rating), rating_delegate_);

  setItemDelegateForColumn(static_cast<int>(Playlist::Column::EBUR128IntegratedLoudness), new Ebur128LoudnessLUFSItemDelegate(this));
  setItemDelegateForColumn(static_cast<int>(Playlist::Column::EBUR128LoudnessRange), new Ebur128LoudnessRangeLUItemDelegate(this));

}

void PlaylistView::setModel(QAbstractItemModel *m) {

  if (model()) {
    // Stop hovering the rating while the hovered index of the old model is still valid, the old playlist can be deleted after switching to another one.
    if (rating_delegate_) {
      RatingHoverOut();
    }

    QObject::disconnect(model(), &QAbstractItemModel::dataChanged, this, &PlaylistView::InvalidateCachedCurrentPixmap);
    QObject::disconnect(model(), &QAbstractItemModel::layoutAboutToBeChanged, this, &PlaylistView::RatingHoverOut);
    QObject::disconnect(model(), &QAbstractItemModel::rowsAboutToBeInserted, this, &PlaylistView::RatingHoverOut);
    QObject::disconnect(model(), &QAbstractItemModel::rowsAboutToBeRemoved, this, &PlaylistView::RatingHoverOut);
    QObject::disconnect(model(), &QAbstractItemModel::modelAboutToBeReset, this, &PlaylistView::RatingHoverOut);
    QObject::disconnect(model(), &QAbstractItemModel::rowsRemoved, this, &PlaylistView::RowsRemoved);

    // When changing the model, always invalidate the current pixmap.
    // If a remote client uses "stop after", without invaliding the stop mark would not appear.
    InvalidateCachedCurrentPixmap();
  }

  QTreeView::setModel(m);

  // Qt creates a new selection model for the view and the header each time the model is changed, and only deletes the old ones with their model or the view.
  // They are deleted later, since the model can be changed from a signal of the old selection model.
  const QList<QAbstractItemView*> views = QList<QAbstractItemView*>() << this << header();
  for (const QAbstractItemView *view : views) {
    const QList<QItemSelectionModel*> selection_models = view->findChildren<QItemSelectionModel*>(Qt::FindDirectChildrenOnly);
    for (QItemSelectionModel *selection_model : selection_models) {
      if (selection_model != selectionModel()) selection_model->deleteLater();
    }
  }

  QObject::connect(model(), &QAbstractItemModel::dataChanged, this, &PlaylistView::InvalidateCachedCurrentPixmap);
  // Stop hovering the rating before the rows change, while the hovered index is still valid, otherwise the hover is painted on the row it moved to, or the cursor is not reset when the row is removed.
  QObject::connect(model(), &QAbstractItemModel::layoutAboutToBeChanged, this, &PlaylistView::RatingHoverOut);
  QObject::connect(model(), &QAbstractItemModel::rowsAboutToBeInserted, this, &PlaylistView::RatingHoverOut);
  QObject::connect(model(), &QAbstractItemModel::rowsAboutToBeRemoved, this, &PlaylistView::RatingHoverOut);
  QObject::connect(model(), &QAbstractItemModel::modelAboutToBeReset, this, &PlaylistView::RatingHoverOut);
  QObject::connect(model(), &QAbstractItemModel::rowsRemoved, this, &PlaylistView::RowsRemoved);

}

void PlaylistView::SetPlaylist(Playlist *playlist) {

  if (playlist_) {
    QObject::disconnect(playlist_, &Playlist::RestoreFinished, this, &PlaylistView::PlaylistRestoreFinished);
    QObject::disconnect(playlist_, &Playlist::MaybeAutoscroll, this, &PlaylistView::MaybeAutoscroll);
    QObject::disconnect(playlist_, &Playlist::destroyed, this, &PlaylistView::PlaylistDestroyed);
    QObject::disconnect(playlist_, &Playlist::QueueChanged, this, &PlaylistView::Update);
    QObject::disconnect(playlist_, &Playlist::rowsAboutToBeInserted, this, &PlaylistView::PlaylistRowsAboutToBeInserted);
    QObject::disconnect(playlist_, &Playlist::rowsInserted, this, &PlaylistView::PlaylistRowsInserted);

    QObject::disconnect(playlist_, &Playlist::DynamicModeChanged, this, &PlaylistView::DynamicModeChanged);
    QObject::disconnect(dynamic_controls_, &DynamicPlaylistControls::Expand, playlist_, &Playlist::ExpandDynamicPlaylist);
    QObject::disconnect(dynamic_controls_, &DynamicPlaylistControls::Repopulate, playlist_, &Playlist::RepopulateDynamicPlaylist);
    QObject::disconnect(dynamic_controls_, &DynamicPlaylistControls::TurnOff, playlist_, &Playlist::TurnOffDynamicPlaylist);
    QObject::disconnect(playlist_, &Playlist::SortStateChanged, this, &PlaylistView::SortStateChanged);
  }

  playlist_ = playlist;
  inserting_playlist_rows_ = false;
  RestoreHeaderState();
  SortStateChanged(playlist->is_sorted(), playlist->sort_column(), playlist->sort_order());
  DynamicModeChanged(playlist->is_dynamic());
  setFocus();

  // The scroll bar still has the position of the previous playlist, start from the top when there is no last played song to jump to.
  currently_autoscrolling_ = true;
  scrollToTop();
  currently_autoscrolling_ = false;
  JumpToLastPlayedTrack();

  QObject::connect(playlist_, &Playlist::RestoreFinished, this, &PlaylistView::PlaylistRestoreFinished);
  QObject::connect(playlist_, &Playlist::MaybeAutoscroll, this, &PlaylistView::MaybeAutoscroll);
  QObject::connect(playlist_, &Playlist::destroyed, this, &PlaylistView::PlaylistDestroyed);
  QObject::connect(playlist_, &Playlist::QueueChanged, this, &PlaylistView::Update);
  // The filter was connected to the playlist before, so it has inserted the rows when PlaylistRowsInserted() is called.
  QObject::connect(playlist_, &Playlist::rowsAboutToBeInserted, this, &PlaylistView::PlaylistRowsAboutToBeInserted);
  QObject::connect(playlist_, &Playlist::rowsInserted, this, &PlaylistView::PlaylistRowsInserted);

  QObject::connect(playlist_, &Playlist::DynamicModeChanged, this, &PlaylistView::DynamicModeChanged);
  QObject::connect(dynamic_controls_, &DynamicPlaylistControls::Expand, playlist_, &Playlist::ExpandDynamicPlaylist);
  QObject::connect(dynamic_controls_, &DynamicPlaylistControls::Repopulate, playlist_, &Playlist::RepopulateDynamicPlaylist);
  QObject::connect(dynamic_controls_, &DynamicPlaylistControls::TurnOff, playlist_, &Playlist::TurnOffDynamicPlaylist);
  QObject::connect(playlist_, &Playlist::SortStateChanged, this, &PlaylistView::SortStateChanged);

}

void PlaylistView::RestoreScrollPosition(const int scroll_position) {

  // This is not a scroll by the user, so the view keeps following the playing song.
  currently_autoscrolling_ = true;
  // The scroll bar has the range of the previous playlist until the rows are laid out.
  doItemsLayout();
  verticalScrollBar()->setValue(scroll_position);
  currently_autoscrolling_ = false;

}

void PlaylistView::LoadHeaderState() {

  Settings s;
  s.beginGroup(PlaylistSettings::kSettingsGroup);
  // Since we use serialized internal data structures, we cannot read anything but the current version
  const int header_state_version = s.value(PlaylistSettings::kStateVersion, PlaylistSettings::kDefaultStateVersion).toInt();
  if (s.contains(PlaylistSettings::kState)) {
    if (header_state_version == kHeaderStateVersion) {
      header_state_ = s.value(PlaylistSettings::kState).toByteArray();
    }
    else {
      // Force header state reset since column indices may have changed between versions
      header_state_.clear();
    }
  }
  if (s.contains(PlaylistSettings::kColumnAlignments)) {
    if (header_state_version == kHeaderStateVersion) {
      column_alignment_ = s.value(PlaylistSettings::kColumnAlignments).value<ColumnAlignmentMap>();
    }
    else {
      // Force column alignment reset since column indices may have changed between versions
      column_alignment_.clear();
    }
  }
  rating_locked_ = s.value(PlaylistSettings::kRatingLocked, PlaylistSettings::kDefaultRatingLocked).toBool();
  s.endGroup();

  if (column_alignment_.isEmpty()) {
    column_alignment_ = DefaultColumnAlignment();
  }

  header_state_loaded_ = true;

}

void PlaylistView::SetHeaderState() {

  if (!header_state_loaded_) return;
  header_state_ = header_->SaveState();

}

void PlaylistView::SortStateChanged(const bool is_sorted, const Playlist::Column column, const Qt::SortOrder sort_order) {

  // Undoing or redoing a sort restores the playlist's item order directly (it doesn't go through a header click), so update the header's sort indicator to match without letting it trigger another sort of its own.
  const QSignalBlocker blocker(header_);
  header_->setSortIndicator(is_sorted ? static_cast<int>(column) : -1, sort_order);
  SetHeaderState();

}

void PlaylistView::ResetHeaderState() {

  set_initial_header_layout_ = true;
  header_state_ = header_->ResetState();
  RestoreHeaderState();

}

void PlaylistView::RestoreHeaderState() {

  if (!header_state_loaded_) LoadHeaderState();

  if (header_state_.isEmpty() || !header_->RestoreState(header_state_)) {
    set_initial_header_layout_ = true;
  }

  if (set_initial_header_layout_) {

    header_->SetStretchEnabled(true);

    header_->HideSection(static_cast<int>(Playlist::Column::TitleSort));
    header_->HideSection(static_cast<int>(Playlist::Column::ArtistSort));
    header_->HideSection(static_cast<int>(Playlist::Column::AlbumSort));
    header_->HideSection(static_cast<int>(Playlist::Column::AlbumArtist));
    header_->HideSection(static_cast<int>(Playlist::Column::AlbumArtistSort));
    header_->HideSection(static_cast<int>(Playlist::Column::Performer));
    header_->HideSection(static_cast<int>(Playlist::Column::PerformerSort));
    header_->HideSection(static_cast<int>(Playlist::Column::Composer));
    header_->HideSection(static_cast<int>(Playlist::Column::ComposerSort));
    header_->HideSection(static_cast<int>(Playlist::Column::Year));
    header_->HideSection(static_cast<int>(Playlist::Column::OriginalYear));
    header_->HideSection(static_cast<int>(Playlist::Column::Disc));
    header_->HideSection(static_cast<int>(Playlist::Column::Genre));
    header_->HideSection(static_cast<int>(Playlist::Column::URL));
    header_->HideSection(static_cast<int>(Playlist::Column::BaseFilename));
    header_->HideSection(static_cast<int>(Playlist::Column::Filesize));
    header_->HideSection(static_cast<int>(Playlist::Column::DateCreated));
    header_->HideSection(static_cast<int>(Playlist::Column::DateModified));
    header_->HideSection(static_cast<int>(Playlist::Column::PlayCount));
    header_->HideSection(static_cast<int>(Playlist::Column::SkipCount));
    header_->HideSection(static_cast<int>(Playlist::Column::LastPlayed));
    header_->HideSection(static_cast<int>(Playlist::Column::Comment));
    header_->HideSection(static_cast<int>(Playlist::Column::Grouping));
    header_->HideSection(static_cast<int>(Playlist::Column::Moodbar));
    header_->HideSection(static_cast<int>(Playlist::Column::Rating));
    header_->HideSection(static_cast<int>(Playlist::Column::HasCUE));
    header_->HideSection(static_cast<int>(Playlist::Column::EBUR128IntegratedLoudness));
    header_->HideSection(static_cast<int>(Playlist::Column::EBUR128LoudnessRange));
    header_->HideSection(static_cast<int>(Playlist::Column::BPM));
    header_->HideSection(static_cast<int>(Playlist::Column::Mood));
    header_->HideSection(static_cast<int>(Playlist::Column::InitialKey));

    header_->ShowSection(static_cast<int>(Playlist::Column::Track));
    header_->ShowSection(static_cast<int>(Playlist::Column::Title));
    header_->ShowSection(static_cast<int>(Playlist::Column::Artist));
    header_->ShowSection(static_cast<int>(Playlist::Column::Album));
    header_->ShowSection(static_cast<int>(Playlist::Column::Samplerate));
    header_->ShowSection(static_cast<int>(Playlist::Column::Bitdepth));
    header_->ShowSection(static_cast<int>(Playlist::Column::Bitrate));
    header_->ShowSection(static_cast<int>(Playlist::Column::Filetype));
    header_->ShowSection(static_cast<int>(Playlist::Column::Source));

    header_->moveSection(header_->visualIndex(static_cast<int>(Playlist::Column::Track)), 0);

    header_->SetColumnWidth(static_cast<int>(Playlist::Column::Track), 0.06);
    header_->SetColumnWidth(static_cast<int>(Playlist::Column::Title), 0.23);
    header_->SetColumnWidth(static_cast<int>(Playlist::Column::Artist), 0.23);
    header_->SetColumnWidth(static_cast<int>(Playlist::Column::Album), 0.23);
    header_->SetColumnWidth(static_cast<int>(Playlist::Column::Length), 0.04);
    header_->SetColumnWidth(static_cast<int>(Playlist::Column::Samplerate), 0.05);
    header_->SetColumnWidth(static_cast<int>(Playlist::Column::Bitdepth), 0.04);
    header_->SetColumnWidth(static_cast<int>(Playlist::Column::Bitrate), 0.04);
    header_->SetColumnWidth(static_cast<int>(Playlist::Column::Filetype), 0.04);
    header_->SetColumnWidth(static_cast<int>(Playlist::Column::Source), 0.04);

    header_state_ = header_->SaveState();
    header_->RestoreState(header_state_);

    set_initial_header_layout_ = false;

  }

  // Make sure at least one column is visible
  bool all_hidden = true;
  for (int i = 0; i < header_->count(); ++i) {
    if (!header_->isSectionHidden(i) && header_->sectionSize(i) > 0) {
      all_hidden = false;
      break;
    }
  }
  if (all_hidden) {
    header_->ShowSection(static_cast<int>(Playlist::Column::Title));
  }

  header_state_restored_ = true;

  Q_EMIT ColumnAlignmentChanged(column_alignment_);

}

void PlaylistView::HeaderSectionResized(const int logical_index, const int old_size, const int new_size) {

  Q_UNUSED(logical_index)
  Q_UNUSED(old_size)

  if (new_size != 0) {
    SetHeaderState();
  }

}

void PlaylistView::ReloadBarPixmaps() {

  currenttrack_bar_left_ = LoadBarPixmap(u":/pictures/currenttrack_bar_left.png"_s, true);
  currenttrack_bar_mid_ = LoadBarPixmap(u":/pictures/currenttrack_bar_mid.png"_s, false);
  currenttrack_bar_right_ = LoadBarPixmap(u":/pictures/currenttrack_bar_right.png"_s, true);

}

QList<QPixmap> PlaylistView::LoadBarPixmap(const QString &filename, const bool keep_aspect_ratio) {

  QImage image(filename);
  QImage image_scaled;
  if (keep_aspect_ratio) {
    image_scaled = image.scaledToHeight(row_height_, Qt::SmoothTransformation);
  }
  else {
    image_scaled = image.scaled(image.width(), row_height_, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
  }

  // Colour the bar with the palette colour
  QPainter p(&image_scaled);
  p.setCompositionMode(QPainter::CompositionMode_SourceAtop);
  p.setOpacity(0.7);
  if (playlist_playing_song_color_.isValid()) {
    p.fillRect(image_scaled.rect(), playlist_playing_song_color_);
  }
  else {
    p.fillRect(image_scaled.rect(), QApplication::palette().color(QPalette::Highlight));
  }
  p.end();

  // Animation steps
  QList<QPixmap> ret;
  ret.reserve(kGlowIntensitySteps);
  for (int i = 0; i < kGlowIntensitySteps; ++i) {
    QImage step(image_scaled.copy());
    p.begin(&step);
    p.setCompositionMode(QPainter::CompositionMode_SourceAtop);
    p.setOpacity(0.4 - 0.6 * sin(static_cast<float>(i) / kGlowIntensitySteps * (M_PI / 2)));
    p.fillRect(step.rect(), Qt::white);
    p.end();
    ret << QPixmap::fromImage(step);
  }

  return ret;

}

void PlaylistView::LoadTinyPlayPausePixmaps(const int desired_size) {

  QImage image_play = QImage(u":/pictures/tiny-play.png"_s).scaled(desired_size, desired_size, Qt::KeepAspectRatio, Qt::SmoothTransformation);
  QImage image_pause = QImage(u":/pictures/tiny-pause.png"_s).scaled(desired_size, desired_size, Qt::KeepAspectRatio, Qt::SmoothTransformation);
  pixmap_tinyplay_ = QPixmap::fromImage(image_play);
  pixmap_tinypause_ = QPixmap::fromImage(image_pause);

}

void PlaylistView::drawTree(QPainter *painter, const QRegion &region) const {

  const_cast<PlaylistView*>(this)->current_paint_region_ = region;
  QTreeView::drawTree(painter, region);
  const_cast<PlaylistView*>(this)->current_paint_region_ = QRegion();

}

void PlaylistView::drawRow(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &idx) const {

  QStyleOptionViewItem opt(option);

  bool is_current = idx.data(Playlist::Role_IsCurrent).toBool();
  bool is_paused = idx.data(Playlist::Role_IsPaused).toBool();

  if (is_current) {

    if (bars_enabled_) {

      const_cast<PlaylistView*>(this)->last_current_item_ = idx;
      const_cast<PlaylistView*>(this)->last_glow_rect_ = opt.rect.translated(horizontalOffset(), verticalOffset());

      int step = glow_intensity_step_;
      if (step >= kGlowIntensitySteps) {
        step = 2 * (kGlowIntensitySteps - 1) - step + 1;
      }

      if (currenttrack_bar_left_.count() < kGlowIntensitySteps ||
          currenttrack_bar_mid_.count() < kGlowIntensitySteps ||
          currenttrack_bar_right_.count() < kGlowIntensitySteps ||
          opt.rect.height() != row_height_) {
        // Recreate the pixmaps if the height changed since last time
        const_cast<PlaylistView*>(this)->row_height_ = opt.rect.height();
        const_cast<PlaylistView*>(this)->ReloadBarPixmaps();
      }

      QRect middle(opt.rect);
      middle.setLeft(middle.left() + currenttrack_bar_left_[0].width());
      middle.setRight(middle.right() - currenttrack_bar_right_[0].width());

      // Selection
      if (selectionModel()->isSelected(idx)) {
        painter->fillRect(opt.rect, opt.palette.color(QPalette::Highlight));
      }

      // Draw the bar
      painter->setRenderHint(QPainter::SmoothPixmapTransform);
      painter->drawPixmap(opt.rect.topLeft(), currenttrack_bar_left_[step]);
      painter->drawPixmap(opt.rect.topRight() - currenttrack_bar_right_[0].rect().topRight(), currenttrack_bar_right_[step]);
      painter->drawPixmap(middle, currenttrack_bar_mid_[step]);

      // Draw the play icon
      QPoint play_pos(currenttrack_bar_left_[0].width() / 3 * 2, (opt.rect.height() - currenttrack_play_.height()) / 2);
      painter->drawPixmap(opt.rect.topLeft() + play_pos, is_paused ? currenttrack_pause_ : currenttrack_play_);

      // Set the font
      opt.palette.setColor(QPalette::Inactive, QPalette::HighlightedText, QApplication::palette().color(QPalette::Active, QPalette::HighlightedText));
      opt.palette.setColor(QPalette::Text, QApplication::palette().color(QPalette::HighlightedText));
      opt.palette.setColor(QPalette::Highlight, Qt::transparent);
      opt.palette.setColor(QPalette::AlternateBase, Qt::transparent);
      opt.decorationSize = QSize(20, 20);

      // Draw the actual row data on top.  We cache this, because it's fairly expensive (1-2ms), and we do it many times per second.
      const int focus_column = FocusColumn(idx);
      if (cached_current_row_rect_ != opt.rect || cached_current_row_row_ != idx.row() || cached_current_row_state_ != opt.state || cached_current_row_focus_column_ != focus_column || cached_current_row_.isNull() || !qFuzzyCompare(cached_current_row_.devicePixelRatio(), devicePixelRatioF())) {
        // We can't update the cache if we're not drawing the entire region,
        // QTreeView clips its drawing to only the columns in the region, so it wouldn't update the whole pixmap properly.
        const bool whole_region = current_paint_region_.boundingRect().width() == viewport()->width();
        if (whole_region) {
          const_cast<PlaylistView*>(this)->UpdateCachedCurrentRowPixmap(opt, idx);
          painter->drawPixmap(opt.rect, cached_current_row_);
        }
        else {
          QTreeView::drawRow(painter, opt, idx);
        }
      }
      else {
        painter->drawPixmap(opt.rect, cached_current_row_);
      }
    }
    else {
      painter->save();
      if (pixmap_tinyplay_.isNull() || pixmap_tinypause_.isNull() || opt.rect.height() != row_height_) {
        const_cast<PlaylistView*>(this)->row_height_ = opt.rect.height();
        const_cast<PlaylistView*>(this)->LoadTinyPlayPausePixmaps(static_cast<int>(static_cast<float>(opt.rect.height()) / 1.4F));
      }
      int pixmap_width = 0;
      int pixmap_height = 0;
      if (is_paused) {
        pixmap_width = pixmap_tinypause_.width();
        pixmap_height = pixmap_tinypause_.height();
      }
      else {
        pixmap_width = pixmap_tinyplay_.width();
        pixmap_height = pixmap_tinyplay_.height();
      }
      QPoint play_pos(pixmap_width / 2, (opt.rect.height() - pixmap_height) / 2);
      if (selectionModel()->isSelected(idx)) {
        painter->fillRect(opt.rect, opt.palette.color(QPalette::Highlight));
      }
      painter->drawPixmap(opt.rect.topLeft() + play_pos, is_paused ? pixmap_tinypause_ : pixmap_tinyplay_);
      painter->restore();
      QTreeView::drawRow(painter, opt, idx);
    }
  }
  else {
    QTreeView::drawRow(painter, opt, idx);
  }

}

// Returns where the play or pause icon of the current track ends, it's drawn at the start of the row regardless of the columns.
// It's the same for both icons, so nothing moves when pausing.
int PlaylistView::CurrentTrackIconRight() const {

  if (bars_enabled_) {
    return currenttrack_bar_left_.isEmpty() ? 0 : currenttrack_bar_left_[0].width() / 3 * 2 + std::max(currenttrack_play_.width(), currenttrack_pause_.width());
  }

  return std::max(pixmap_tinyplay_.width() / 2 + pixmap_tinyplay_.width(), pixmap_tinypause_.width() / 2 + pixmap_tinypause_.width());

}

// Returns the part of the cell where the content is drawn, for the current track it starts after the play or pause icon.
// The position without scrolling is used, so the content doesn't move inside the column when scrolling sideways.
QRect PlaylistView::ContentRect(const QRect &rect, const QModelIndex &idx) const {

  if (!idx.data(Playlist::Role_IsCurrent).toBool()) return rect;

  const int offset = CurrentTrackIconRight() - (rect.left() + horizontalOffset());
  if (offset <= 0) return rect;

  QRect content_rect(rect);
  content_rect.setLeft(std::min(rect.left() + offset, rect.right() + 1));

  return content_rect;

}

// Returns the column of the current cell when it's in the row and the playlist has focus, otherwise -1.
int PlaylistView::FocusColumn(const QModelIndex &idx) const {

  const QModelIndex current = currentIndex();
  return hasFocus() && current.isValid() && current.row() == idx.row() ? current.column() : -1;

}

void PlaylistView::UpdateCachedCurrentRowPixmap(QStyleOptionViewItem option, const QModelIndex &idx) {  // clazy:exclude=function-args-by-ref

  cached_current_row_rect_ = option.rect;
  cached_current_row_row_ = idx.row();
  cached_current_row_state_ = option.state;
  cached_current_row_focus_column_ = FocusColumn(idx);

  option.rect.moveTo(0, 0);
  const qreal device_pixel_ratio = devicePixelRatioF();
  cached_current_row_ = QPixmap(static_cast<int>(option.rect.width() * device_pixel_ratio), static_cast<int>(option.rect.height() * device_pixel_ratio));
  cached_current_row_.setDevicePixelRatio(device_pixel_ratio);
  cached_current_row_.fill(Qt::transparent);

  QPainter p(&cached_current_row_);
  QTreeView::drawRow(&p, option, idx);

}

void PlaylistView::InvalidateCachedCurrentPixmap() {
  cached_current_row_ = QPixmap();
}

void PlaylistView::timerEvent(QTimerEvent *event) {
  QTreeView::timerEvent(event);
  if (event->timerId() == glow_timer_.timerId()) GlowIntensityChanged();
}

void PlaylistView::GlowIntensityChanged() {
  glow_intensity_step_ = (glow_intensity_step_ + 1) % (kGlowIntensitySteps * 2);

  viewport()->update(last_glow_rect_.translated(-horizontalOffset(), -verticalOffset()));
}

void PlaylistView::StopGlowing() {

  currently_glowing_ = false;
  glow_timer_.stop();
  glow_intensity_step_ = kGlowIntensitySteps;

}

void PlaylistView::StartGlowing() {

  currently_glowing_ = true;
  if (isVisible() && glow_enabled_) {
    glow_timer_.start(1500 / kGlowIntensitySteps, this);
  }

}

void PlaylistView::hideEvent(QHideEvent *e) {
  glow_timer_.stop();
  QTreeView::hideEvent(e);
}

void PlaylistView::showEvent(QShowEvent *e) {

  if (currently_glowing_ && glow_enabled_) {
    glow_timer_.start(1500 / kGlowIntensitySteps, this);
  }

  MaybeAutoscroll(Playlist::AutoScroll::Maybe);

  QTreeView::showEvent(e);

}

bool PlaylistView::IsFilterKey(const QKeyEvent *event) {

  if (event->key() == Qt::Key_Backspace || event->key() == Qt::Key_Escape) {
    return event->modifiers() == Qt::NoModifier;
  }

  // The text is typed in the filter, also capital letters, letters which are not in A to Z, and digits from the keypad, but not shortcuts.
  if (event->modifiers() & Qt::MetaModifier) return false;
#ifdef Q_OS_MACOS
  // The Option key is used to type characters, and is reported as Alt.
  if (event->modifiers() & Qt::ControlModifier) return false;
#else
  // AltGr is reported as both Ctrl and Alt on Windows, only one of them is a shortcut.
  if (event->modifiers().testFlag(Qt::ControlModifier) != event->modifiers().testFlag(Qt::AltModifier)) return false;
#endif

  // Characters like emojis are two UTF-16 code units, which are not printable on their own.
  const QString text = event->text();
  if (text.isEmpty() || !text.isValidUtf16()) return false;
  const QList<uint> characters = text.toUcs4();
  return std::all_of(characters.cbegin(), characters.cend(), [](const uint c) { return QChar::isPrint(c); });

}

void PlaylistView::keyPressEvent(QKeyEvent *event) {

  if (event->key() == Qt::Key_Control || event->key() == Qt::Key_Shift) {
    RatingHoverOut();
  }

  if (!model() || state() == QAbstractItemView::EditingState) {
    QTreeView::keyPressEvent(event);
  }
  else if (event == QKeySequence::Delete) {
    RemoveSelected();
    event->accept();
  }
#ifdef Q_OS_MACOS
  else if (event->key() == Qt::Key_Backspace) {
    RemoveSelected();
    event->accept();
  }
#endif
  else if (event == QKeySequence::Copy) {
    CopyCurrentSongToClipboard();
  }
  else if (event->key() == Qt::Key_Enter || event->key() == Qt::Key_Return) {
    if (currentIndex().isValid()) Q_EMIT PlayItem(currentIndex(), Playlist::AutoScroll::Never);
    event->accept();
  }
  else if (event->modifiers() != Qt::ControlModifier && event->key() == Qt::Key_Space) {
    Q_EMIT PlayPause();
    event->accept();
  }
  else if (event->key() == Qt::Key_Left) {
    Q_EMIT SeekBackward();
    event->accept();
  }
  else if (event->key() == Qt::Key_Right) {
    Q_EMIT SeekForward();
    event->accept();
  }
  else if (filter_shown_ && IsFilterKey(event)) {
    Q_EMIT FocusOnFilterSignal(event);
    event->accept();
  }
  else {
    QTreeView::keyPressEvent(event);
  }

}

int PlaylistView::FirstShownColumn() const {

  for (int visual_index = 0; visual_index < header_->count(); ++visual_index) {
    const int logical_index = header_->logicalIndex(visual_index);
    if (!header_->isSectionHidden(logical_index)) {
      return logical_index;
    }
  }

  return header_->logicalIndex(0);

}

void PlaylistView::contextMenuEvent(QContextMenuEvent *e) {

  QModelIndex index;
  QPoint global_pos = e->globalPos();
  if (e->reason() == QContextMenuEvent::Keyboard) {
    index = currentIndex();
    if (index.isValid()) {
      // The column of the current index can be hidden, then the menu is shown at the row.
      QRect rect = visualRect(index);
      if (rect.isEmpty()) {
        rect = visualRect(index.sibling(index.row(), FirstShownColumn()));
      }
      // The cell can have no width, or be scrolled out of view, so the menu is shown at the nearest position in the view.
      if (rect.height() > 0) {
        const QPoint center = rect.center();
        const QPoint pos(std::clamp(center.x(), 0, std::max(0, viewport()->width() - 1)), std::clamp(center.y(), 0, std::max(0, viewport()->height() - 1)));
        global_pos = viewport()->mapToGlobal(pos);
      }
    }
  }
  else {
    index = indexAt(e->pos());
  }

  Q_EMIT ShowPlaylistContextMenu(global_pos, index);
  e->accept();

}

void PlaylistView::RemoveSelected() {

  int rows_removed = 0;
  QItemSelection selection(selectionModel()->selection());

  if (!playlist_ || selection.isEmpty()) {
    return;
  }

  // Store the last selected row, which is the last in the list
  int last_row = selection.last().top();

  // The rows of all the ranges are removed at once, as one undo step.
  QList<int> source_rows;
  for (const QItemSelectionRange &range : std::as_const(selection)) {
    if (range.top() < last_row) rows_removed += range.height();
    for (int row = range.top(); row <= range.bottom(); ++row) {
      // The view shows the playlist through the filter, except in the smart playlist search preview.
      source_rows << (model() == playlist_->filter() ? playlist_->filter()->mapToSource(model()->index(row, 0, range.parent())).row() : row);
    }
  }

  // The current index can become invalid when the rows are removed.
  const int current_column = currentIndex().isValid() ? currentIndex().column() : 0;

  playlist_->removeRows(source_rows);

  int new_row = last_row - rows_removed;
  // Select the new current item, we want always the item after the last selected, or the new last row when there is none.
  const QModelIndex new_idx = model()->index(qMin(new_row, model()->rowCount() - 1), current_column);
  if (new_idx.isValid()) {
    // The keyboard continues from the current index, so it must be the selected row.
    // The view scrolls to it when it's not shown, that's not a scroll by the user, so the view keeps following the playing song.
    const QScopedValueRollback<bool> autoscrolling(currently_autoscrolling_, true);
    selectionModel()->setCurrentIndex(new_idx, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
  }

}

QList<int> PlaylistView::GetEditableColumns(const int row) {

  // The columns which can be edited depend on the song of the row, songs like CUE tracks can't be edited at all.
  QList<int> columns;
  if (row < 0 || row >= model()->rowCount()) return columns;
  QHeaderView *h = header();
  for (int col = 0; col < h->count(); col++) {
    if (h->isSectionHidden(col)) continue;
    const QModelIndex idx = model()->index(row, col);
    if (idx.flags() & Qt::ItemIsEditable) columns << h->visualIndex(col);
  }
  std::sort(columns.begin(), columns.end());
  return columns;

}

QModelIndex PlaylistView::NextEditableIndex(const QModelIndex &current) {

  QHeaderView *h = header();
  const int current_visual_index = h->visualIndex(current.column());
  const QList<int> columns = GetEditableColumns(current.row());
  for (const int visual_index : columns) {
    if (visual_index > current_visual_index) {
      return model()->index(current.row(), h->logicalIndex(visual_index));
    }
  }

  // After the last editable column, editing continues in the first editable column of the next row, when the next row can't be edited, editing ends.
  const QList<int> next_row_columns = GetEditableColumns(current.row() + 1);
  if (next_row_columns.isEmpty()) return QModelIndex();

  return model()->index(current.row() + 1, h->logicalIndex(next_row_columns.first()));

}

QModelIndex PlaylistView::PrevEditableIndex(const QModelIndex &current) {

  QHeaderView *h = header();
  const int current_visual_index = h->visualIndex(current.column());
  const QList<int> columns = GetEditableColumns(current.row());
  for (qsizetype i = columns.count() - 1; i >= 0; --i) {
    if (columns[i] < current_visual_index) {
      return model()->index(current.row(), h->logicalIndex(columns[i]));
    }
  }

  // Before the first editable column, editing continues in the last editable column of the previous row, when the previous row can't be edited, editing ends.
  const QList<int> previous_row_columns = GetEditableColumns(current.row() - 1);
  if (previous_row_columns.isEmpty()) return QModelIndex();

  return model()->index(current.row() - 1, h->logicalIndex(previous_row_columns.last()));

}

void PlaylistView::commitData(QWidget *editor) {

  // The edit can remove the row from the filtered playlist, then another row becomes the current row, and this function is called again for it, so the index is stored after the edit.
  const QPersistentModelIndex edited_index(currentIndex());

  const bool nested = committing_edit_;
  if (!nested) {
    committing_edit_ = true;
    if (const QAbstractProxyModel *proxy_model = qobject_cast<const QAbstractProxyModel*>(selectionModel()->model())) {
      const QModelIndexList selected_indexes = selectionModel()->selectedRows();
      edited_selection_.reserve(selected_indexes.count());
      for (const QModelIndex &idx : selected_indexes) {
        edited_selection_ << QPersistentModelIndex(proxy_model->mapToSource(idx));
      }
    }
  }

  QTreeView::commitData(editor);

  if (!nested) {
    edited_selection_.clear();
    committing_edit_ = false;
  }

  edited_index_ = edited_index;

}

void PlaylistView::closeEditor(QWidget *editor, const QAbstractItemDelegate::EndEditHint hint) {

  if (hint == QAbstractItemDelegate::NoHint) {
    QTreeView::closeEditor(editor, QAbstractItemDelegate::SubmitModelCache);
  }
  else if (hint == QAbstractItemDelegate::EditNextItem || hint == QAbstractItemDelegate::EditPreviousItem) {

    // When the edited row is no longer shown, editing ends instead of continuing with another song.
    QModelIndex idx;
    if (edited_index_.isValid()) {
      if (hint == QAbstractItemDelegate::EditNextItem) {
        idx = NextEditableIndex(edited_index_);
      }
      else {
        idx = PrevEditableIndex(edited_index_);
      }
    }

    if (idx.isValid()) {
      QTreeView::closeEditor(editor, QAbstractItemDelegate::NoHint);
      setCurrentIndex(idx);
      QAbstractItemView::edit(idx);
    }
    else {
      QTreeView::closeEditor(editor, QAbstractItemDelegate::SubmitModelCache);
    }
  }
  else {
    QTreeView::closeEditor(editor, hint);
  }

}

void PlaylistView::mouseMoveEvent(QMouseEvent *event) {

  // Check whether rating section is locked by user or not
  if (!rating_locked_) {
    QModelIndex idx = indexAt(event->pos());
    // Clicking the rating with Ctrl or Shift changes the selection instead of setting the rating, so the rating isn't shown.
    if (idx.isValid() && idx.data(Playlist::Role_CanSetRating).toBool() && !(event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier))) {
      RatingHoverIn(idx, event->pos());
    }
    else if (rating_delegate_->is_mouse_over()) {
      RatingHoverOut();
    }
  }

  // Moving the mouse with only the back or forward button pressed would start dragging the selected songs.
  const bool only_skip_buttons = IsSkipButton(Qt::BackButton) && event->buttons() != Qt::NoButton && !(event->buttons() & ~(Qt::BackButton | Qt::ForwardButton));

  if (!drag_over_ && !only_skip_buttons) {
    QTreeView::mouseMoveEvent(event);
  }

}

void PlaylistView::leaveEvent(QEvent *e) {

  if (rating_delegate_->is_mouse_over() && !rating_locked_) {
    RatingHoverOut();
  }

  QTreeView::leaveEvent(e);

}

// Returns whether the button is the back or forward button, which skip to the previous or next song.
bool PlaylistView::IsSkipButton(const Qt::MouseButton button) const {

  // The smart playlist search preview has no edit triggers, and doesn't control the player.
  return editTriggers() != QAbstractItemView::NoEditTriggers && (button == Qt::BackButton || button == Qt::ForwardButton);

}

void PlaylistView::SkipSong(const QMouseEvent *event) {

  if (!indexAt(event->pos()).isValid()) return;

  if (event->button() == Qt::BackButton) {
    player_->Previous();
  }
  else {
    player_->Next();
  }

}

void PlaylistView::mousePressEvent(QMouseEvent *event) {

  if (editTriggers() == QAbstractItemView::NoEditTriggers) {
    QTreeView::mousePressEvent(event);
    return;
  }

  // The back and forward buttons are not passed on, since QTreeView handles them like the left button, and would select the song, and play it when the button is pressed twice.
  if (IsSkipButton(event->button())) {
    SkipSong(event);
    return;
  }

  // Ctrl or Shift can be pressed while another widget has the keyboard focus, then the rating shown while hovering is still shown, but clicking changes the selection, so the songs would look rated.
  if (event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier)) {
    RatingHoverOut();
  }

  QModelIndex idx = indexAt(event->pos());
  if (idx.isValid()) {
    switch (event->button()) {
      case Qt::LeftButton:{
        // Clicking with Ctrl or Shift changes the selection, the songs are not rated.
        if (idx.data(Playlist::Role_CanSetRating).toBool() && !rating_locked_ && !(event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier))) {
          // Calculate which star was clicked
          float new_rating = RatingPainter::RatingForPos(event->pos(), ContentRect(visualRect(idx), idx));
          if (selectionModel()->isSelected(idx)) {
            // Update all the selected item ratings.
            // The rows are taken from the selection ranges, the list of all selected cells has a cell for each column of each row, so it's slow to make and to search with a large selection.
            QSet<int> rows;
            QModelIndexList src_index_list;
            const QItemSelection selection = selectionModel()->selection();
            for (const QItemSelectionRange &range : selection) {
              if (idx.column() < range.left() || idx.column() > range.right()) continue;
              for (int row = range.top(); row <= range.bottom(); ++row) {
                const QModelIndex rating_index = model()->index(row, idx.column());
                if (!rows.contains(row) && rating_index.data(Playlist::Role_CanSetRating).toBool()) {
                  rows.insert(row);
                  src_index_list << playlist_->filter()->mapToSource(rating_index);
                }
              }
            }
            if (!src_index_list.isEmpty()) {
              playlist_->RateSongs(src_index_list, new_rating);
            }
          }
          else {
            // Update only this item rating
            playlist_->RateSong(playlist_->filter()->mapToSource(idx), new_rating);
          }
        }
        break;
      }
      default:
        break;
    }
  }

  inhibit_autoscroll_ = true;
  inhibit_autoscroll_timer_->start();

  QTreeView::mousePressEvent(event);

}

void PlaylistView::mouseReleaseEvent(QMouseEvent *event) {

  if (IsSkipButton(event->button())) return;

  QTreeView::mouseReleaseEvent(event);

}

void PlaylistView::mouseDoubleClickEvent(QMouseEvent *event) {

  // The second of two quick presses is a double click instead of a press.
  if (IsSkipButton(event->button())) {
    SkipSong(event);
    return;
  }

  QTreeView::mouseDoubleClickEvent(event);

}

void PlaylistView::scrollContentsBy(const int dx, const int dy) {

  if (dx != 0) {
    InvalidateCachedCurrentPixmap();
  }
  cached_tree_ = QPixmap();

  QTreeView::scrollContentsBy(dx, dy);

  if (!currently_autoscrolling_) {
    // We only want to do this if the scroll was initiated by the user
    inhibit_autoscroll_ = true;
    inhibit_autoscroll_timer_->start();
  }

}

void PlaylistView::updateGeometries() {

  // The view is scrolled when the range of the scroll bars gets smaller, like when the view is enlarged, or songs are removed, while it's scrolled to the end.
  // This is not a scroll by the user, so the view keeps following the playing song.
  const QScopedValueRollback<bool> autoscrolling(currently_autoscrolling_, true);
  QTreeView::updateGeometries();

}

void PlaylistView::InhibitAutoscrollTimeout() {
  // For 30 seconds after the user clicks on or scrolls the playlist we promise not to automatically scroll the view to keep up with a track change.
  inhibit_autoscroll_ = false;
}

void PlaylistView::MaybeAutoscroll(const Playlist::AutoScroll autoscroll) {

  if (autoscroll == Playlist::AutoScroll::Always || (autoscroll == Playlist::AutoScroll::Maybe && !inhibit_autoscroll_)) {
    JumpToCurrentlyPlayingTrack();
  }

}

void PlaylistView::ScrollToRow(const QModelIndex &idx, const QAbstractItemView::ScrollHint hint) {

  // QTreeView also scrolls sideways to the column, and does nothing for a hidden column when scrolling per pixel.
  const int horizontal_position = horizontalScrollBar()->value();
  scrollTo(idx.sibling(idx.row(), FirstShownColumn()), hint);
  horizontalScrollBar()->setValue(horizontal_position);

}

void PlaylistView::JumpToCurrentlyPlayingTrack() {

  Q_ASSERT(playlist_);

  if (playlist_->current_row() == -1) return;

  QModelIndex current = playlist_->filter()->mapFromSource(playlist_->index(playlist_->current_row(), 0));
  if (!current.isValid()) return;

  // Only the vertical position matters, the columns can be scrolled out of view.
  const QRect rect = visualRect(current.sibling(current.row(), FirstShownColumn()));
  if (rect.height() > 0 && rect.top() >= 0 && rect.bottom() < viewport()->height()) return;

  // Usage of the "Jump to the currently playing track" action shall enable autoscroll
  inhibit_autoscroll_ = false;

  // Scroll to the item
  currently_autoscrolling_ = true;
  ScrollToRow(current, QAbstractItemView::PositionAtCenter);
  currently_autoscrolling_ = false;

}

void PlaylistView::JumpToLastPlayedTrack() {

  Q_ASSERT(playlist_);

  if (playlist_->last_played_row() == -1) return;

  QModelIndex last_played = playlist_->filter()->mapFromSource(playlist_->index(playlist_->last_played_row(), 0));
  if (!last_played.isValid()) return;

  // Selecting the song can scroll to it too, also sideways.
  currently_autoscrolling_ = true;
  const int horizontal_position = horizontalScrollBar()->value();

  // Select last played song
  last_current_item_ = last_played;
  setCurrentIndex(last_current_item_);
  horizontalScrollBar()->setValue(horizontal_position);

  // Scroll to the item
  ScrollToRow(last_played, QAbstractItemView::PositionAtCenter);
  currently_autoscrolling_ = false;

}

void PlaylistView::PlaylistRestoreFinished() {

  // Songs can be added and selected while the playlist is restored, then the selection is kept, and the last played song is not selected.
  if (selectionModel() && selectionModel()->hasSelection()) return;

  JumpToLastPlayedTrack();

}

void PlaylistView::paintEvent(QPaintEvent *event) {

  // Reimplemented to draw the background image.
  // Reimplemented also to draw the drop indicator
  // When the user is dragging some stuff over the playlist paintEvent gets called for the entire viewport every time the user moves the mouse.
  // The drawTree is kinda expensive, so we cache the result and draw from the cache while the user is dragging.
  // The cached pixmap gets invalidated in dragLeaveEvent, dropEvent and scrollContentsBy.

  // Draw background
  if (background_image_type_ == AppearanceSettings::BackgroundImageType::Custom || background_image_type_ == AppearanceSettings::BackgroundImageType::Album) {
    if (!background_image_.isNull() || !previous_background_image_.isNull()) {
      QPainter background_painter(viewport());

      int pb_height = height() - header_->height();
      int pb_width = verticalScrollBar()->isVisible() ? width() - style()->pixelMetric(QStyle::PM_ScrollBarExtent) : width();

      // Check if we should recompute the background image
      if (pb_height != last_height_ || pb_width != last_width_ || force_background_redraw_) {

        if (background_image_.isNull()) {
          cached_scaled_background_image_ = QPixmap();
        }
        else {
          if (background_image_stretch_) {
            if (background_image_keep_aspect_ratio_) {
              if (background_image_do_not_cut_) {
                cached_scaled_background_image_ = QPixmap::fromImage(background_image_.scaled(pb_width, pb_height, Qt::KeepAspectRatio, Qt::SmoothTransformation));
              }
              else {
                if (pb_height >= pb_width) {
                  cached_scaled_background_image_ = QPixmap::fromImage(background_image_.scaledToHeight(pb_height, Qt::SmoothTransformation));
                }
                else {
                  cached_scaled_background_image_ = QPixmap::fromImage(background_image_.scaledToWidth(pb_width, Qt::SmoothTransformation));
                }
              }
            }
            else {
              cached_scaled_background_image_ = QPixmap::fromImage(background_image_.scaled(pb_width, pb_height, Qt::IgnoreAspectRatio, Qt::SmoothTransformation));
            }
          }
          else {
            int resize_width = std::min(std::min(background_image_.size().width(), pb_width), background_image_maxsize_);
            int resize_height = std::min(std::min(background_image_.size().height(), pb_height), background_image_maxsize_);
            cached_scaled_background_image_ = QPixmap::fromImage(background_image_.scaled(resize_width, resize_height, Qt::KeepAspectRatio, Qt::SmoothTransformation));
          }
        }

        last_height_ = pb_height;
        last_width_ = pb_width;
        force_background_redraw_ = false;
      }

      // Actually draw the background image
      if (!cached_scaled_background_image_.isNull()) {
        // Set opactiy only if needed, as this deactivate hardware acceleration
        if (!qFuzzyCompare(previous_background_image_opacity_, static_cast<qreal>(0.0))) {
          background_painter.setOpacity(1.0 - previous_background_image_opacity_);
        }
        switch (background_image_position_) {
          case AppearanceSettings::BackgroundImagePosition::UpperLeft:
            current_background_image_x_ = 0;
            current_background_image_y_ = 0;
            break;
          case AppearanceSettings::BackgroundImagePosition::UpperRight:
            current_background_image_x_ = (pb_width - cached_scaled_background_image_.width());
            current_background_image_y_ = 0;
            break;
          case AppearanceSettings::BackgroundImagePosition::Middle:
            current_background_image_x_ = ((pb_width - cached_scaled_background_image_.width()) / 2);
            current_background_image_y_ = ((pb_height - cached_scaled_background_image_.height()) / 2);
            break;
          case AppearanceSettings::BackgroundImagePosition::BottomLeft:
            current_background_image_x_ = 0;
            current_background_image_y_ = (pb_height - cached_scaled_background_image_.height());
            break;
          case AppearanceSettings::BackgroundImagePosition::BottomRight:
          default:
            current_background_image_x_ = (pb_width - cached_scaled_background_image_.width());
            current_background_image_y_ = (pb_height - cached_scaled_background_image_.height());
        }
        background_painter.drawPixmap(current_background_image_x_, current_background_image_y_, cached_scaled_background_image_);
      }
      // Draw the previous background image if we're fading
      if (!previous_background_image_.isNull()) {
        background_painter.setOpacity(previous_background_image_opacity_);
        background_painter.drawPixmap(previous_background_image_x_, previous_background_image_y_, previous_background_image_);
      }
    }
  }

  QPainter p(viewport());

  if (drop_indicator_row_ != -1) {
    const qreal device_pixel_ratio = devicePixelRatioF();
    if (cached_tree_.isNull() || !qFuzzyCompare(cached_tree_.devicePixelRatio(), device_pixel_ratio)) {
      cached_tree_ = QPixmap(static_cast<int>(size().width() * device_pixel_ratio), static_cast<int>(size().height() * device_pixel_ratio));
      cached_tree_.setDevicePixelRatio(device_pixel_ratio);
      cached_tree_.fill(Qt::transparent);

      // All the rows are drawn in the cache, the paint event can be for only a part of the viewport, like the rows shown by scrolling, and the cache is used for the whole viewport.
      QPainter cache_painter(&cached_tree_);
      drawTree(&cache_painter, QRegion(viewport()->rect()));
    }

    p.drawPixmap(0, 0, cached_tree_);
  }
  else {
    drawTree(&p, event->region());
    return;
  }

  const int first_column = FirstShownColumn();

  // Find the y position of the drop indicator
  QModelIndex drop_index = model()->index(drop_indicator_row_, first_column);
  int drop_pos = -1;
  switch (dropIndicatorPosition()) {
    case QAbstractItemView::OnItem:
      return;  // Don't draw anything

    case QAbstractItemView::AboveItem:
      drop_pos = visualRect(drop_index).top();
      break;

    case QAbstractItemView::BelowItem:
      drop_pos = visualRect(drop_index).bottom() + 1;
      break;

    case QAbstractItemView::OnViewport:
      if (model()->rowCount() == 0) {
        drop_pos = 1;
      }
      else {
        drop_pos = 1 + visualRect(model()->index(model()->rowCount() - 1, first_column)).bottom();
      }
      break;
  }

  // Draw a nice gradient first
  QColor line_color(QApplication::palette().color(QPalette::Highlight));
  QColor shadow_color(line_color.lighter(140));
  QColor shadow_fadeout_color(shadow_color);
  shadow_color.setAlpha(255);
  shadow_fadeout_color.setAlpha(0);

  QLinearGradient gradient(QPoint(0, drop_pos - kDropIndicatorGradientWidth), QPoint(0, drop_pos + kDropIndicatorGradientWidth));
  gradient.setColorAt(0.0, shadow_fadeout_color);
  gradient.setColorAt(0.5, shadow_color);
  gradient.setColorAt(1.0, shadow_fadeout_color);
  QPen gradient_pen(QBrush(gradient), kDropIndicatorGradientWidth * 2);
  p.setPen(gradient_pen);
  p.drawLine(QPoint(0, drop_pos), QPoint(width(), drop_pos));

  // Now draw the line on top
  QPen line_pen(line_color, kDropIndicatorWidth);
  p.setPen(line_pen);
  p.drawLine(QPoint(0, drop_pos), QPoint(width(), drop_pos));

}

void PlaylistView::dragMoveEvent(QDragMoveEvent *event) {

  QTreeView::dragMoveEvent(event);

  QModelIndex idx(indexAt(event->position().toPoint()));

  drop_indicator_row_ = idx.isValid() ? idx.row() : 0;

}

void PlaylistView::dragEnterEvent(QDragEnterEvent *event) {

  QTreeView::dragEnterEvent(event);
  cached_tree_ = QPixmap();
  // Qt before 6.7 doesn't send a leave event when the drag was rejected.
  drag_over_ = event->isAccepted();

}

void PlaylistView::dragLeaveEvent(QDragLeaveEvent *event) {

  QTreeView::dragLeaveEvent(event);
  cached_tree_ = QPixmap();
  drag_over_ = false;
  drop_indicator_row_ = -1;

}

void PlaylistView::dropEvent(QDropEvent *event) {

  QTreeView::dropEvent(event);
  cached_tree_ = QPixmap();
  drop_indicator_row_ = -1;
  drag_over_ = false;

}

void PlaylistView::PlaylistDestroyed() {
  playlist_ = nullptr;
  // We'll get a SetPlaylist() soon
}

void PlaylistView::ReloadSettings() {

  Settings s;

  s.beginGroup(PlaylistSettings::kSettingsGroup);
  bars_enabled_ = s.value(PlaylistSettings::kShowBars, PlaylistSettings::kDefaultShowBars).toBool();
#ifdef Q_OS_MACOS
  bool glow_effect = false;
#else
  bool glow_effect = true;
#endif
  glow_enabled_ = bars_enabled_ && s.value(PlaylistSettings::kGlowEffect, glow_effect).toBool();
  bool editmetadatainline = s.value(PlaylistSettings::kEditMetadataInline, PlaylistSettings::kDefaultEditMetadataInline).toBool();
  select_track_ = s.value(PlaylistSettings::kSelectTrack, PlaylistSettings::kDefaultSelectTrack).toBool();
  setAlternatingRowColors(s.value(PlaylistSettings::kAlternatingRowColors, PlaylistSettings::kDefaultAlternatingRowColors).toBool());
  s.endGroup();

  s.beginGroup(AppearanceSettings::kSettingsGroup);
  QVariant background_image_type_var = s.value(AppearanceSettings::kBackgroundImageType);
  QVariant background_image_position_var = s.value(AppearanceSettings::kBackgroundImagePosition);
  int background_image_maxsize = s.value(AppearanceSettings::kBackgroundImageMaxSize).toInt();
  if (background_image_maxsize <= 10) background_image_maxsize = 9000;
  QString background_image_filename = s.value(AppearanceSettings::kBackgroundImageFilename).toString();
  bool background_image_stretch = s.value(AppearanceSettings::kBackgroundImageStretch, AppearanceSettings::kDefaultBackgroundImageStretch).toBool();
  bool background_image_do_not_cut = s.value(AppearanceSettings::kBackgroundImageDoNotCut, AppearanceSettings::kDefaultBackgroundImageDoNotCut).toBool();
  bool background_image_keep_aspect_ratio = s.value(AppearanceSettings::kBackgroundImageKeepAspectRatio, AppearanceSettings::kDefaultBackgroundImageKeepAspectRatio).toBool();
  int blur_radius = s.value(AppearanceSettings::kBackgroundImageBlurRadius, AppearanceSettings::kDefaultBackgroundImageBlurRadius).toInt();
  int opacity_level = s.value(AppearanceSettings::kBackgroundImageOpacityLevel, AppearanceSettings::kDefaultBackgroundImageOpacityLevel).toInt();
  QColor playlist_playing_song_color = s.value(AppearanceSettings::kPlaylistPlayingSongColor).value<QColor>();
  if (playlist_playing_song_color != playlist_playing_song_color_) {
    row_height_ = -1;
  }
  playlist_playing_song_color_ = playlist_playing_song_color;
  s.endGroup();

  if (glow_enabled_) {
    if (currently_glowing_ && isVisible()) StartGlowing();
  }
  else {
    glow_timer_.stop();
    glow_intensity_step_ = kGlowIntensitySteps;
  }

  // Background:
  AppearanceSettings::BackgroundImageType background_image_type(AppearanceSettings::kDefaultBackgroundImageType);
  if (background_image_type_var.isValid()) {
    background_image_type = static_cast<AppearanceSettings::BackgroundImageType>(background_image_type_var.toInt());
  }
  else {
    background_image_type = AppearanceSettings::kDefaultBackgroundImageType;
  }

  AppearanceSettings::BackgroundImagePosition background_image_position(AppearanceSettings::kDefaultBackgroundImagePosition);
  if (background_image_position_var.isValid()) {
    background_image_position = static_cast<AppearanceSettings::BackgroundImagePosition>(background_image_position_var.toInt());
  }
  else {
    background_image_position = AppearanceSettings::kDefaultBackgroundImagePosition;
  }

  // Check if background properties have changed.
  // We change properties only if they have actually changed, to avoid to call set_background_image when it is not needed,
  // as this will cause the fading animation to start again.
  // This also avoid to do useless "force_background_redraw".

  if (
      !background_initialized_ ||
      background_image_type != background_image_type_ ||
      background_image_filename != background_image_filename_ ||
      background_image_position != background_image_position_ ||
      background_image_maxsize != background_image_maxsize_ ||
      background_image_stretch != background_image_stretch_ ||
      background_image_do_not_cut != background_image_do_not_cut_ ||
      background_image_keep_aspect_ratio != background_image_keep_aspect_ratio_ ||
      blur_radius_ != blur_radius ||
      opacity_level_ != opacity_level
     ) {

    background_initialized_ = true;
    background_image_type_ = background_image_type;
    background_image_filename_ = background_image_filename;
    background_image_position_ = background_image_position;
    background_image_maxsize_ = background_image_maxsize;
    background_image_stretch_ = background_image_stretch;
    background_image_do_not_cut_ = background_image_do_not_cut;
    background_image_keep_aspect_ratio_ = background_image_keep_aspect_ratio;
    blur_radius_ = blur_radius;
    opacity_level_ = opacity_level;

    if (background_image_type_ == AppearanceSettings::BackgroundImageType::Custom) {
      set_background_image(QImage(background_image_filename));
    }
    else if (background_image_type_ == AppearanceSettings::BackgroundImageType::Album) {
      set_background_image(current_song_cover_art_);
    }
    else {
      // User changed background image type to something that will not be painted through paintEvent: reset all background images.
      // This avoids to use old (deprecated) images for fading when selecting Album or Custom background image type later.
      set_background_image(QImage());
      cached_scaled_background_image_ = QPixmap();
      previous_background_image_ = QPixmap();
    }
    setProperty("default_background_enabled", background_image_type_ == AppearanceSettings::BackgroundImageType::Default);
    setProperty("strawbs_background_enabled", background_image_type_ == AppearanceSettings::BackgroundImageType::Strawbs);
    Q_EMIT BackgroundPropertyChanged();
    force_background_redraw_ = true;
  }

  EditTriggers edit_triggers = editTriggers();
  if (editmetadatainline) {
    edit_triggers |= QAbstractItemView::SelectedClicked;
  }
  else {
    edit_triggers &= ~QAbstractItemView::SelectedClicked;
  }
  setEditTriggers(edit_triggers);

}

void PlaylistView::SaveSettings() {

  if (!header_state_loaded_ || read_only_settings_) return;

  Settings s;
  s.beginGroup(PlaylistSettings::kSettingsGroup);
  s.setValue(PlaylistSettings::kStateVersion, kHeaderStateVersion);
  s.setValue(PlaylistSettings::kState, header_->SaveState());
  s.setValue(PlaylistSettings::kColumnAlignments, QVariant::fromValue<ColumnAlignmentMap>(column_alignment_));
  s.setValue(PlaylistSettings::kRatingLocked, rating_locked_);
  s.endGroup();

}

void PlaylistView::StretchChanged(const bool stretch) {

  if (!header_state_loaded_) return;

  setHorizontalScrollBarPolicy(stretch ? Qt::ScrollBarAlwaysOff : Qt::ScrollBarAsNeeded);
  SetHeaderState();

}

void PlaylistView::resizeEvent(QResizeEvent *e) {

  QTreeView::resizeEvent(e);

  if (dynamic_controls_->isVisible()) {
    RepositionDynamicControls();
  }

}

void PlaylistView::changeEvent(QEvent *event) {

  if (event->type() == QEvent::PaletteChange) {
    // The current track bar is colored with the highlight color and the cached row is drawn with the palette text color.
    // The bar is created again when it's drawn, when the row height is known.
    currenttrack_bar_left_.clear();
    currenttrack_bar_mid_.clear();
    currenttrack_bar_right_.clear();
    InvalidateCachedCurrentPixmap();
  }

  QTreeView::changeEvent(event);

}

bool PlaylistView::eventFilter(QObject *object, QEvent *event) {

  if (event->type() == QEvent::Enter && (object == horizontalScrollBar() || object == verticalScrollBar())) {
    return false;  // clazy:exclude=base-class-event
  }
  return QAbstractItemView::eventFilter(object, event);

}

void PlaylistView::PlaylistRowsAboutToBeInserted() {
  inserting_playlist_rows_ = true;
}

void PlaylistView::PlaylistRowsInserted() {
  inserting_playlist_rows_ = false;
}

void PlaylistView::rowsInserted(const QModelIndex &parent, const int start, const int end) {

  const bool at_end = end == model()->rowCount(parent) - 1;

  QTreeView::rowsInserted(parent, start, end);

  if (at_end && inserting_playlist_rows_ && playlist_ && !playlist_->is_dynamic()) {
    // If the rows were inserted at the end of the playlist then let's scroll the view so the user can see.
    // Rows are also inserted in the view when the filter is changed or cleared, these are not new.
    // However, don't do this for dynamic playlists as they continuously add items at the end, and we want to keep the current playing track visible instead.
    // This is not a scroll by the user, so the view keeps following the playing song.
    currently_autoscrolling_ = true;
    ScrollToRow(model()->index(start, 0, parent), QAbstractItemView::PositionAtTop);
    currently_autoscrolling_ = false;
  }

}

void PlaylistView::rowsAboutToBeRemoved(const QModelIndex &parent, const int start, const int end) {

  // When the current index is removed, a row next to it is made the current index, and the view would scroll to that.
  // The rows can be removed without the user, like the history of a dynamic playlist, so the view stays where it is.
  // The selection model can change the current index after this function, so scrolling is turned on again in RowsRemoved().
  auto_scroll_before_removal_ = hasAutoScroll();
  setAutoScroll(false);

  QTreeView::rowsAboutToBeRemoved(parent, start, end);

}

void PlaylistView::RowsRemoved() {
  setAutoScroll(auto_scroll_before_removal_);
}

ColumnAlignmentMap PlaylistView::DefaultColumnAlignment() {

  ColumnAlignmentMap ret;

  ret[static_cast<int>(Playlist::Column::Year)] =
  ret[static_cast<int>(Playlist::Column::OriginalYear)] =
  ret[static_cast<int>(Playlist::Column::Track)] =
  ret[static_cast<int>(Playlist::Column::Disc)] =
  ret[static_cast<int>(Playlist::Column::Length)] =
  ret[static_cast<int>(Playlist::Column::Samplerate)] =
  ret[static_cast<int>(Playlist::Column::Bitdepth)] =
  ret[static_cast<int>(Playlist::Column::Bitrate)] =
  ret[static_cast<int>(Playlist::Column::Filesize)] =
  ret[static_cast<int>(Playlist::Column::PlayCount)] =
  ret[static_cast<int>(Playlist::Column::SkipCount)] =
  ret[static_cast<int>(Playlist::Column::BPM)] =
 (Qt::AlignRight | Qt::AlignVCenter);

  return ret;

}

void PlaylistView::SetColumnAlignment(const int section, const Qt::Alignment alignment) {

  if (section < 0) return;

  column_alignment_[section] = alignment;
  Q_EMIT ColumnAlignmentChanged(column_alignment_);
  InvalidateCachedCurrentPixmap();
  viewport()->update();
  SaveSettings();

}

Qt::Alignment PlaylistView::column_alignment(int section) const {
  return column_alignment_.value(section, Qt::AlignLeft | Qt::AlignVCenter);
}

void PlaylistView::CopyCurrentSongToClipboard() const {

  // There is no current song after a search without matches, the clipboard is kept then.
  if (!currentIndex().isValid()) return;

  // Get the display text of all visible columns.
  QStringList columns;

  for (int i = 0; i < header()->count(); ++i) {
    if (header()->isSectionHidden(i)) {
      continue;
    }

    const QVariant var_data = model()->data(currentIndex().sibling(currentIndex().row(), i));
    if (var_data.metaType().id() == QMetaType::QString) {
      columns << var_data.toString();
    }
  }

  // Get the song's URL
  const QUrl url = model()->data(currentIndex().sibling(currentIndex().row(), static_cast<int>(Playlist::Column::URL))).toUrl();

  QMimeData *mime_data = new QMimeData;
  mime_data->setUrls(QList<QUrl>() << url);
  mime_data->setText(columns.join(" - "_L1));

  QApplication::clipboard()->setMimeData(mime_data);

}

void PlaylistView::SongChanged(const Song &song) {

  song_playing_ = song;

  if (!playlist_) return;

  // The song also changes when a stream gets a new title or the playing track is edited or started again, the selection is kept then.
  const QModelIndex playing_track = playlist_->index(playlist_->current_row(), 0);
  if (!playing_track.isValid() || playing_track_ == playing_track) return;
  playing_track_ = playing_track;

  // Changing the current index while editing would save the unfinished text, so the playing track is not selected then.
  if (select_track_ && state() != QAbstractItemView::EditingState) {
    const QModelIndex current_index = playlist_->filter()->mapFromSource(playing_track);
    if (!current_index.isValid()) return;
    // Selecting the playing track doesn't scroll to it, that's done by MaybeAutoscroll(), but not just after the user clicked on or scrolled the playlist.
    const bool auto_scroll = hasAutoScroll();
    setAutoScroll(false);
    selectionModel()->setCurrentIndex(current_index, QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);
    setAutoScroll(auto_scroll);
  }

}

void PlaylistView::Playing() {}

void PlaylistView::Stopped() {

  playing_track_ = QPersistentModelIndex();

  if (song_playing_ == Song()) return;
  song_playing_ = Song();
  StopGlowing();
  AlbumCoverLoaded(Song());

}

void PlaylistView::AlbumCoverLoaded(const Song &song, const AlbumCoverLoaderResult &result) {

  if (song != Song() && song_playing_ == Song()) return;

  // Without a cover, the image is the default cover, which is not used as the background.
  const bool has_cover = result.success && result.type != AlbumCoverLoaderResult::Type::None && result.type != AlbumCoverLoaderResult::Type::Unset;
  const QImage cover_art = has_cover ? result.album_cover.image : QImage();
  if (cover_art == current_song_cover_art_) return;

  current_song_cover_art_ = cover_art;

  if (background_image_type_ == AppearanceSettings::BackgroundImageType::Album) {
    set_background_image(current_song_cover_art_);
    force_background_redraw_ = true;
    update();
  }

}

// Save image as the background_image_ after applying some modifications (opacity, ...).
// Should be used instead of modifying background_image_ directly
void PlaylistView::set_background_image(const QImage &image) {

  // Save previous image, for fading.
  // The scaled image is only updated when it's painted, which doesn't happen while the window is minimized, so it's only the previous image when it was painted after the image was set, otherwise it can be the image from before, like the cover of the album played before stopping.
  // When it was not painted, the previous image which is still fading out is kept.
  if (!force_background_redraw_) {
    previous_background_image_ = cached_scaled_background_image_;
    previous_background_image_x_ = current_background_image_x_;
    previous_background_image_y_ = current_background_image_y_;
  }

  if (image.isNull() || image.format() == QImage::Format_ARGB32) {
    background_image_ = image;
  }
  else {
    background_image_ = image.convertToFormat(QImage::Format_ARGB32);
  }

  if (!background_image_.isNull()) {
    // Apply opacity filter: scale (not overwrite!) the alpha channel
    uchar *bits = background_image_.bits();
    for (int i = 0; i < background_image_.height() * background_image_.bytesPerLine(); i += 4) {
      bits[i + 3] = static_cast<uchar>(bits[i + 3] * (opacity_level_ / 100.0));
    }

    if (blur_radius_ != 0) {
      QImage blurred(background_image_.size(), QImage::Format_ARGB32_Premultiplied);
      blurred.fill(Qt::transparent);
      QPainter blur_painter(&blurred);
      qt_blurImage(&blur_painter, background_image_, blur_radius_, true, false);
      blur_painter.end();

      background_image_ = blurred;
    }
  }

  if (isVisible()) {
    previous_background_image_opacity_ = 1.0;
    if (fade_animation_->state() != QTimeLine::State::NotRunning) {
      fade_animation_->stop();
    }
    fade_animation_->start();
  }

}

void PlaylistView::FadePreviousBackgroundImage(const qreal value) {

  previous_background_image_opacity_ = value;
  if (qFuzzyCompare(previous_background_image_opacity_, static_cast<qreal>(0.0))) {
    previous_background_image_ = QPixmap();
    previous_background_image_opacity_ = 0.0;
  }

  update();

}

void PlaylistView::focusInEvent(QFocusEvent *event) {

  QTreeView::focusInEvent(event);

  if (event->reason() == Qt::TabFocusReason || event->reason() == Qt::BacktabFocusReason) {
    // If there's a current item but no selection it probably means the list was filtered, and the selected item does not match the filter.
    // If there's only 1 item in the view it is now impossible to select that item without using the mouse.
    const QModelIndex &current = selectionModel()->currentIndex();
    if (current.isValid() && selectionModel()->selectedIndexes().isEmpty()) {
      QItemSelection new_selection(current.sibling(current.row(), 0), current.sibling(current.row(), current.model()->columnCount(current.parent()) - 1));
      selectionModel()->select(new_selection, QItemSelectionModel::Select);
    }
  }

}

void PlaylistView::DynamicModeChanged(const bool dynamic) {

  if (dynamic) {
    RepositionDynamicControls();
    dynamic_controls_->show();
  }
  else {
    dynamic_controls_->hide();
  }

}

void PlaylistView::RepositionDynamicControls() {

  dynamic_controls_->resize(dynamic_controls_->sizeHint());
  dynamic_controls_->move((width() - dynamic_controls_->width()) / 2, height() - dynamic_controls_->height() - 20);

}

void PlaylistView::SetRatingLockStatus(const bool state) {

  if (!header_state_loaded_) return;

  rating_locked_ = state;

}

void PlaylistView::UpdateVisibleSelectedRatings() {

  if (!selectionModel()->hasSelection()) return;

  // Only go through the visible rows, this is called for every mouse move, and the selection can be large.
  const int rating_column = static_cast<int>(Playlist::Column::Rating);
  const QModelIndex first_index = indexAt(QPoint(columnViewportPosition(rating_column), 0));
  if (!first_index.isValid()) return;

  const int row_count = model()->rowCount();
  for (int row = first_index.row(); row < row_count; ++row) {
    const QModelIndex idx = model()->index(row, rating_column);
    if (visualRect(idx).top() > viewport()->rect().bottom()) break;
    if (selectionModel()->isSelected(idx)) update(idx);
  }

}

void PlaylistView::RatingHoverIn(const QModelIndex &idx, const QPoint pos) {

  if (editTriggers() == QAbstractItemView::NoEditTriggers) {
    return;
  }

  const QModelIndex old_index = rating_delegate_->mouse_over_index();
  rating_delegate_->set_mouse_over(idx, pos);
  setCursor(Qt::PointingHandCursor);

  update(idx);
  update(old_index);
  UpdateVisibleSelectedRatings();

  // The hovered rating is also shown on the other selected rows, which can include the playing row.
  InvalidateCachedCurrentPixmap();

}

void PlaylistView::RatingHoverOut() {

  // This is also called when rows change, so only when hovering the rating, the rating delegate is created by Init().
  if (!rating_delegate_ || editTriggers() == QAbstractItemView::NoEditTriggers || !rating_delegate_->is_mouse_over()) {
    return;
  }

  const QModelIndex old_index = rating_delegate_->mouse_over_index();
  rating_delegate_->set_mouse_out();
  setCursor(QCursor());

  update(old_index);
  UpdateVisibleSelectedRatings();

  InvalidateCachedCurrentPixmap();

}

void PlaylistView::startDrag(const Qt::DropActions drop_actions) {

  const QModelIndexList indexes = selectedIndexes();
  if (indexes.isEmpty()) return;
  QMimeData *mimedata = model()->mimeData(indexes);
  if (!mimedata) return;

  QDrag *drag = new QDrag(this);
  drag->setMimeData(mimedata);
  drag->exec(drop_actions, Qt::CopyAction);

}
