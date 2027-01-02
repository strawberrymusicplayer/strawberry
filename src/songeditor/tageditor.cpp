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
#include <functional>
#include <iterator>
#include <memory>
#include <optional>

#include <QtGlobal>
#include <QCoreApplication>
#include <QtConcurrentRun>
#include <QFuture>
#include <QFutureWatcher>
#include <QObject>
#include <QWidget>
#include <QDialog>
#include <QItemSelectionModel>
#include <QAbstractItemModel>
#include <QDir>
#include <QAction>
#include <QDateTime>
#include <QList>
#include <QMap>
#include <QSet>
#include <QHash>
#include <QIODevice>
#include <QVariant>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QPixmap>
#include <QPalette>
#include <QColor>
#include <QFont>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QShortcut>
#include <QSize>
#include <QSpinBox>
#include <QCheckBox>
#include <QSplitter>
#include <QTabWidget>
#include <QTextEdit>
#include <QPlainTextEdit>
#include <QKeySequence>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QDialogButtonBox>
#include <QPushButton>
#include <QComboBox>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QScrollArea>
#include <QtEvents>

#include "constants/timeconstants.h"
#include "core/iconloader.h"
#include "core/logging.h"
#include "settings/settings.h"
#include "constants/collectionsettings.h"
#include "utilities/strutils.h"
#include "utilities/timeutils.h"
#include "utilities/fileutils.h"
#include "utilities/mimeutils.h"
#include "utilities/lrcutils.h"
#include "utilities/imageutils.h"
#include "utilities/coveroptions.h"
#include "tagger/taggerclient.h"
#include "tagger/tagid3v2version.h"
#include "widgets/busyindicator.h"
#include "widgets/lineedit.h"
#include "widgets/textedit.h"
#include "widgets/spinbox.h"
#include "widgets/checkbox.h"
#include "widgets/ratingbox.h"
#include "collection/collectionbackend.h"
#include "playlist/playlist.h"
#include "playlist/tagcompleter.h"
#ifdef HAVE_TAGFETCHER
#  include "tagfetcher/tagfetcher.h"
#  include "trackselectiondialog.h"
#endif
#include "covermanager/albumcoverchoicecontroller.h"
#include "covermanager/albumcoverloader.h"
#include "covermanager/albumcoverloaderoptions.h"
#include "covermanager/albumcoverloaderresult.h"
#include "covermanager/coverproviders.h"
#include "covermanager/currentalbumcoverloader.h"
#include "covermanager/albumcoverimageresult.h"
#include "songeditor.h"
#include "tageditor.h"
#include "ui_tageditor.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

#ifdef __clang__
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Wunused-const-variable"
#endif

namespace {
// The settings group has the name from before the class was renamed, so the saved settings are kept.
constexpr char kSettingsGroup[] = "EditTagDialog";
constexpr int kSmallImageSize = 128;

// ID3v2 version constants
constexpr int kID3v2_Version_3 = 3;
constexpr int kID3v2_Version_4 = 4;
constexpr int kComboBoxIndex_ID3v2_3 = 0;
constexpr int kComboBoxIndex_ID3v2_4 = 1;
}  // namespace

const char TagEditor::kArtDifferentHintText[] = QT_TR_NOOP("Different art across multiple songs.");

#ifdef __clang__
#  pragma clang diagnostic pop
#endif

TagEditor::TagEditor(const SharedPtr<NetworkAccessManager> network,
                     const SharedPtr<TaggerClient> tagger_client,
                     const SharedPtr<CollectionBackend> collection_backend,
                     const SharedPtr<AlbumCoverLoader> albumcover_loader,
                     const SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader,
                     const SharedPtr<CoverProviders> cover_providers,
                     const SharedPtr<LyricsProviders> lyrics_providers,
                     const SharedPtr<StreamingServices> streaming_services,
                     QWidget *parent)
    : SongEditor(tagger_client, collection_backend, lyrics_providers, parent),
      ui_(new Ui_TagEditor),
      albumcover_loader_(albumcover_loader),
      current_albumcover_loader_(current_albumcover_loader),
      cover_providers_(cover_providers),
      album_cover_choice_controller_(new AlbumCoverChoiceController(this)),
#ifdef HAVE_TAGFETCHER
      tag_fetcher_(new TagFetcher(network, this)),
      results_dialog_(new TrackSelectionDialog(tagger_client, this)),
#endif
      cover_menu_(new QMenu(this)),
      image_no_cover_thumbnail_(ImageUtils::GenerateNoCoverImage(QSize(128, 128), devicePixelRatioF())),
      summary_cover_art_id_(0),
      tags_cover_art_id_(0),
      cover_art_is_set_(false) {

  QObject::connect(&*albumcover_loader_, &AlbumCoverLoader::AlbumCoverLoaded, this, &TagEditor::AlbumCoverLoaded);

#ifdef HAVE_TAGFETCHER
  QObject::connect(tag_fetcher_, &TagFetcher::ResultAvailable, results_dialog_, &TrackSelectionDialog::FetchTagFinished, Qt::QueuedConnection);
  QObject::connect(tag_fetcher_, &TagFetcher::Progress, results_dialog_, &TrackSelectionDialog::FetchTagProgress);
  QObject::connect(results_dialog_, &TrackSelectionDialog::SongChosen, this, &TagEditor::FetchTagSongChosen);
  QObject::connect(results_dialog_, &TrackSelectionDialog::finished, tag_fetcher_, &TagFetcher::Cancel);
#endif
  album_cover_choice_controller_->Init(network, tagger_client, collection_backend, albumcover_loader, current_albumcover_loader, cover_providers, streaming_services);

  ui_->setupUi(this);
  ui_->splitter->setSizes(QList<int>() << 200 << width() - 200);

  // The lyrics tabs are added, and the fields in the tabs are found.
  InitSongEditor(ui_->song_list, ui_->tab_widget, ui_->button_box, ui_->loading_label);

  ui_->fetch_tag->setIcon(QPixmap::fromImage(QImage(u":/pictures/musicbrainz.png"_s)));
#ifdef HAVE_TAGFETCHER
  ui_->fetch_tag->setEnabled(true);
#else
  ui_->fetch_tag->setEnabled(false);
#endif

  // Set the colour of all the labels on the summary page
  const bool light = palette().color(QPalette::Base).value() > 128;
  const QColor color = palette().color(QPalette::WindowText);
  QPalette summary_label_palette(palette());
  summary_label_palette.setColor(QPalette::WindowText, light ? color.lighter(150) : color.darker(150));

  const QList<QLabel*> labels = ui_->tab_summary->findChildren<QLabel*>();
  for (QLabel *label : labels) {
    if (label->property("field_label").toBool()) {
      label->setPalette(summary_label_palette);
    }
  }

  QObject::connect(ui_->playcount_reset, &QPushButton::clicked, this, &TagEditor::ResetPlayStatistics);
  QObject::connect(ui_->rating, &RatingWidget::RatingChanged, this, &TagEditor::SongRated);
#ifdef HAVE_TAGFETCHER
  QObject::connect(ui_->fetch_tag, &QPushButton::clicked, this, &TagEditor::FetchTag);
#endif

  QList<QAction*> actions = album_cover_choice_controller_->GetAllActions();

  QObject::connect(album_cover_choice_controller_, &AlbumCoverChoiceController::Error, this, &TagEditor::Error);
  QObject::connect(album_cover_choice_controller_->cover_from_file_action(), &QAction::triggered, this, &TagEditor::LoadCoverFromFile);
  QObject::connect(album_cover_choice_controller_->cover_to_file_action(), &QAction::triggered, this, &TagEditor::SaveCoverToFile);
  QObject::connect(album_cover_choice_controller_->cover_from_url_action(), &QAction::triggered, this, &TagEditor::LoadCoverFromURL);
  QObject::connect(album_cover_choice_controller_->search_for_cover_action(), &QAction::triggered, this, &TagEditor::SearchForCover);
  QObject::connect(album_cover_choice_controller_->unset_cover_action(), &QAction::triggered, this, &TagEditor::UnsetCover);
  QObject::connect(album_cover_choice_controller_->clear_cover_action(), &QAction::triggered, this, &TagEditor::ClearCover);
  QObject::connect(album_cover_choice_controller_->delete_cover_action(), &QAction::triggered, this, &TagEditor::DeleteCover);
  QObject::connect(album_cover_choice_controller_->show_cover_action(), &QAction::triggered, this, &TagEditor::ShowCover);
  QObject::connect(ui_->checkbox_embedded_cover, &QCheckBox::toggled, album_cover_choice_controller_, &AlbumCoverChoiceController::set_save_embedded_cover_override);

  cover_menu_->addActions(actions);

  ui_->tags_art_button->setMenu(cover_menu_);

  ui_->tags_art->installEventFilter(this);
  ui_->tags_art->setAcceptDrops(true);

  ui_->summary_art->installEventFilter(this);

  new TagCompleter(collection_backend, Playlist::Column::Artist, ui_->artist);
  new TagCompleter(collection_backend, Playlist::Column::ArtistSort, ui_->artistsort);
  new TagCompleter(collection_backend, Playlist::Column::Album, ui_->album);
  new TagCompleter(collection_backend, Playlist::Column::AlbumSort, ui_->albumsort);
  new TagCompleter(collection_backend, Playlist::Column::AlbumArtist, ui_->albumartist);
  new TagCompleter(collection_backend, Playlist::Column::AlbumArtistSort, ui_->albumartistsort);
  new TagCompleter(collection_backend, Playlist::Column::Genre, ui_->genre);
  new TagCompleter(collection_backend, Playlist::Column::Composer, ui_->composer);
  new TagCompleter(collection_backend, Playlist::Column::ComposerSort, ui_->composersort);
  new TagCompleter(collection_backend, Playlist::Column::Performer, ui_->performer);
  new TagCompleter(collection_backend, Playlist::Column::PerformerSort, ui_->performersort);
  new TagCompleter(collection_backend, Playlist::Column::Grouping, ui_->grouping);
  new TagCompleter(collection_backend, Playlist::Column::Mood, ui_->mood);
  new TagCompleter(collection_backend, Playlist::Column::TitleSort, ui_->titlesort);

  // Both decimal separators are accepted.
  ui_->bpm->setValidator(new QRegularExpressionValidator(QRegularExpression(u"\\d{0,4}([.,]\\d{0,6})?"_s), ui_->bpm));

}

QString TagEditor::SettingsGroup() const {

  return QLatin1String(kSettingsGroup);

}

TagEditor::~TagEditor() {
  delete ui_;
}

void TagEditor::showEvent(QShowEvent *e) {

  if (!e->spontaneous()) {
    album_cover_choice_controller_->ReloadSettings();
    cover_types_ = AlbumCoverLoaderOptions::LoadTypes();
  }

  // Restores the geometry and the current tab.
  SongEditor::showEvent(e);

}

void TagEditor::LoadingChanged(const bool loading) {

#ifdef HAVE_TAGFETCHER
  ui_->fetch_tag->setEnabled(!loading);
#else
  Q_UNUSED(loading)
#endif

}

void TagEditor::NoSongs() {

  // Show a summary with empty information
  UpdateSummaryTab(Song());
  ui_->tab_widget->setCurrentWidget(ui_->tab_summary);

}

bool TagEditor::eventFilter(QObject *o, QEvent *e) {

  if (e->type() == QEvent::Wheel) {
    if (QAbstractSpinBox *spinbox = qobject_cast<QAbstractSpinBox*>(o)) {
      if (!spinbox->hasFocus()) {
        QCoreApplication::sendEvent(ui_->scrollarea->viewport(), e);
        return true;
      }
    }
  }

  if (o == ui_->tags_art) {
    switch (e->type()) {
      case QEvent::MouseButtonRelease:{
        QMouseEvent *mouse_event = static_cast<QMouseEvent*>(e);
        if (mouse_event && mouse_event->button() == Qt::RightButton) {
          cover_menu_->popup(mouse_event->globalPosition().toPoint());
        }
        break;
      }

      case QEvent::MouseButtonDblClick:
        ShowCover();
        break;

      case QEvent::DragEnter:{
        QDragEnterEvent *event = static_cast<QDragEnterEvent*>(e);
        if (AlbumCoverChoiceController::CanAcceptDrag(event)) {
          event->acceptProposedAction();
        }
        break;
      }

      case QEvent::Drop:{
        const AlbumCoverImageResult result = album_cover_choice_controller_->LoadImageFromDrop(static_cast<QDropEvent*>(e));
        if (result.is_valid()) UpdateCover(UpdateCoverAction::New, result);
        break;
      }

      default:
        break;
    }
  }
  if (o == ui_->summary_art) {
    switch (e->type()) {
      case QEvent::MouseButtonDblClick:
        ShowCover();
        break;
      default:
        break;
    }
  }

  return SongEditor::eventFilter(o, e);

}

bool TagEditor::IsSameCoverResult(const AlbumCoverImageResult &cover_result1, const AlbumCoverImageResult &cover_result2) {

  if (cover_result1.image_data != cover_result2.image_data) return false;
  if (!cover_result1.image_data.isEmpty()) return true;
  return cover_result1.image == cover_result2.image;

}

void TagEditor::UpdateSelection(const QModelIndexList &indexes) {

  // If we're editing multiple songs then we have to disable certain tabs
  const bool multiple = indexes.count() > 1;
  ui_->tab_widget->setTabEnabled(ui_->tab_widget->indexOf(ui_->tab_summary), !multiple);

  if (multiple) {
    UpdateSummaryTab(Song());
    UpdateStatisticsTab(Song());
  }
  else {
    UpdateSummaryTab(data_.value(indexes.first().row()).original_);
    UpdateStatisticsTab(data_.value(indexes.first().row()).original_);
  }

  const Song first_song = data_.value(indexes.first().row()).original_;
  const UpdateCoverAction first_cover_action = data_.value(indexes.first().row()).cover_action_;
  bool art_different = false;
  bool action_different = false;
  bool albumartist_enabled = false;
  bool albumartistsort_enabled = false;
  bool composer_enabled = false;
  bool composersort_enabled = false;
  bool performer_enabled = false;
  bool performersort_enabled = false;
  bool grouping_enabled = false;
  bool genre_enabled = false;
  bool mood_enabled = false;
  bool bpm_enabled = false;
  bool compilation_enabled = false;
  bool rating_enabled = false;
  bool comment_enabled = false;
  bool titlesort_enabled = false;
  bool artistsort_enabled = false;
  bool albumsort_enabled = false;
  bool has_id3v2_support = false;
  int id3v2_version = 0;
  bool id3v2_version_different = false;
  for (const QModelIndex &idx : indexes) {
    if (data_.value(idx.row()).cover_action_ == UpdateCoverAction::None) {
      data_[idx.row()].cover_result_ = AlbumCoverImageResult();
    }
    const Song song = data_.value(idx.row()).original_;
    // The cover of the first song is loaded and set for all songs when they have the same cover, so the new covers of different albums are compared, otherwise the cover of one album would be set for the other albums.
    if (data_.value(idx.row()).cover_action_ != first_cover_action || (first_cover_action != UpdateCoverAction::None && !IsSameCoverResult(data_[idx.row()].cover_result_, data_[indexes.first().row()].cover_result_))) {
      action_different = true;
    }
    if (data_.value(idx.row()).cover_action_ != first_cover_action ||
        song.art_manual() != first_song.art_manual() ||
        song.art_embedded() != first_song.art_embedded() ||
        song.art_automatic() != first_song.art_automatic() ||
        (song.art_embedded() && first_song.art_embedded() && (first_song.collection_albumartist() != song.collection_albumartist() || first_song.album() != song.album() || !first_song.IsOnSameDisc(song)))
    ) {
      art_different = true;
    }
    if (song.albumartist_supported()) {
      albumartist_enabled = true;
    }
    if (song.albumartistsort_supported()) {
      albumartistsort_enabled = true;
    }
    if (song.composer_supported()) {
      composer_enabled = true;
    }
    if (song.composersort_supported()) {
      composersort_enabled = true;
    }
    if (song.performer_supported()) {
      performer_enabled = true;
    }
    if (song.performersort_supported()) {
      performersort_enabled = true;
    }
    if (song.grouping_supported()) {
      grouping_enabled = true;
    }
    if (song.genre_supported()) {
      genre_enabled = true;
    }
    if (song.mood_supported()) {
      mood_enabled = true;
    }
    if (song.bpm_supported()) {
      bpm_enabled = true;
    }
    if (song.compilation_supported()) {
      compilation_enabled = true;
    }
    if (song.rating_supported()) {
      rating_enabled = true;
    }
    if (song.comment_supported()) {
      comment_enabled = true;
    }
    if (song.titlesort_supported()) {
      titlesort_enabled = true;
    }
    if (song.artistsort_supported()) {
      artistsort_enabled = true;
    }
    if (song.albumsort_supported()) {
      albumsort_enabled = true;
    }
    if (song.id3v2_tags_supported()) {
      has_id3v2_support = true;
      if (id3v2_version == 0) {
        id3v2_version = song.id3v2_version();
      }
      else if (id3v2_version != song.id3v2_version()) {
        id3v2_version_different = true;
      }
    }
  }

  QString summary;
  if (indexes.count() == 1) {
    summary += "<p><b>"_L1 + first_song.PrettyTitleWithArtist().toHtmlEscaped() + "</b></p>"_L1;
  }
  else {
    summary += "<p><b>"_L1;
    summary += tr("%1 songs selected.").arg(indexes.count());
    summary += "</b></p>"_L1;
  }
  // Keep the base HTML so the art summary can be appended later without losing the rich-text formatting (toPlainText() would strip the bold markup).
  tags_summary_text_ = summary;
  ui_->tags_summary->setText(summary);

  const bool enable_change_art = first_song.is_local_collection_song();
  ui_->tags_art_button->setEnabled(enable_change_art);
  if ((art_different && first_cover_action != UpdateCoverAction::New) || action_different) {
    tags_cover_art_id_ = 0;  // Cancels any pending art load.
    ui_->tags_art->clear();
    ui_->tags_art->setText(QLatin1String(kArtDifferentHintText));
    album_cover_choice_controller_->show_cover_action()->setEnabled(false);
    album_cover_choice_controller_->cover_to_file_action()->setEnabled(false);
    album_cover_choice_controller_->cover_from_file_action()->setEnabled(enable_change_art);
    album_cover_choice_controller_->cover_from_url_action()->setEnabled(enable_change_art);
    album_cover_choice_controller_->search_for_cover_action()->setEnabled(enable_change_art);
    album_cover_choice_controller_->unset_cover_action()->setEnabled(enable_change_art);
    album_cover_choice_controller_->clear_cover_action()->setEnabled(enable_change_art);
    album_cover_choice_controller_->delete_cover_action()->setEnabled(enable_change_art);
    album_cover_choice_controller_->search_for_cover_action()->setEnabled(enable_change_art);
  }
  else {
    ui_->tags_art->clear();
    album_cover_choice_controller_->show_cover_action()->setEnabled(first_song.has_valid_art() && !first_song.art_unset());
    album_cover_choice_controller_->cover_to_file_action()->setEnabled(first_song.has_valid_art() && !first_song.art_unset());
    album_cover_choice_controller_->cover_from_file_action()->setEnabled(enable_change_art);
    album_cover_choice_controller_->cover_from_url_action()->setEnabled(enable_change_art);
    album_cover_choice_controller_->search_for_cover_action()->setEnabled(cover_providers_->HasAnyProviders() && enable_change_art);
    album_cover_choice_controller_->unset_cover_action()->setEnabled(enable_change_art && !first_song.art_unset());
    album_cover_choice_controller_->clear_cover_action()->setEnabled(enable_change_art && (!first_song.art_manual().isEmpty() || first_song.art_unset()));
    album_cover_choice_controller_->delete_cover_action()->setEnabled(enable_change_art && (first_song.art_embedded() || !first_song.art_automatic().isEmpty() || !first_song.art_manual().isEmpty()));
    AlbumCoverLoaderOptions cover_options(AlbumCoverLoaderOptions::Option::RawImageData | AlbumCoverLoaderOptions::Option::OriginalImage | AlbumCoverLoaderOptions::Option::ScaledImage | AlbumCoverLoaderOptions::Option::PadScaledImage);
    cover_options.types = cover_types_;
    cover_options.desired_scaled_size = QSize(kSmallImageSize, kSmallImageSize);
    cover_options.device_pixel_ratio = devicePixelRatioF();
    if (data_.value(indexes.first().row()).cover_action_ == UpdateCoverAction::None) {
      tags_cover_art_id_ = albumcover_loader_->LoadImageAsync(cover_options, first_song);
    }
    else {
      tags_cover_art_id_ = albumcover_loader_->LoadImageAsync(cover_options, data_[indexes.first().row()].cover_result_);
    }
  }

  const bool embedded_cover = first_song.save_embedded_cover_supported() && (first_song.art_embedded() || album_cover_choice_controller_->get_collection_save_album_cover_type() == CoverOptions::CoverType::Embedded);
  ui_->checkbox_embedded_cover->setChecked(embedded_cover);
  album_cover_choice_controller_->set_save_embedded_cover_override(embedded_cover);

  ui_->albumartist->setEnabled(albumartist_enabled);
  ui_->albumartistsort->setEnabled(albumartistsort_enabled);
  ui_->composer->setEnabled(composer_enabled);
  ui_->composersort->setEnabled(composersort_enabled);
  ui_->performer->setEnabled(performer_enabled);
  ui_->performersort->setEnabled(performersort_enabled);
  ui_->grouping->setEnabled(grouping_enabled);
  ui_->genre->setEnabled(genre_enabled);
  ui_->mood->setEnabled(mood_enabled);
  ui_->bpm->setEnabled(bpm_enabled);
  ui_->compilation->setEnabled(compilation_enabled);
  ui_->rating->setEnabled(rating_enabled);
  ui_->comment->setEnabled(comment_enabled);
  ui_->titlesort->setEnabled(titlesort_enabled);
  ui_->artistsort->setEnabled(artistsort_enabled);
  ui_->albumsort->setEnabled(albumsort_enabled);

  ui_->label_id3v2_version->setVisible(has_id3v2_support);
  ui_->combobox_id3v2_version->setVisible(has_id3v2_support);

  if (has_id3v2_support) {
    // Set default based on existing version(s)
    if (id3v2_version_different || id3v2_version == 0) {
      // Mixed versions or unknown - default to ID3v2.4
      ui_->combobox_id3v2_version->setCurrentIndex(kComboBoxIndex_ID3v2_4);
    }
    else if (id3v2_version == kID3v2_Version_3) {
      ui_->combobox_id3v2_version->setCurrentIndex(kComboBoxIndex_ID3v2_3);
    }
    else {
      ui_->combobox_id3v2_version->setCurrentIndex(kComboBoxIndex_ID3v2_4);
    }
  }

}

void TagEditor::SetText(QLabel *label, const int value, const QString &suffix, const QString &def) {
  label->setText(value <= 0 ? def : (QString::number(value) + QLatin1Char(' ') + suffix));
}

void TagEditor::SetDate(QLabel *label, const qint64 time) {

  if (time <= 0) {
    label->setText(QObject::tr("Unknown"));
  }
  else {
    label->setText(QDateTime::fromSecsSinceEpoch(time).toString(QLocale::system().dateTimeFormat(QLocale::LongFormat)));
  }

}

void TagEditor::UpdateSummaryTab(const Song &song) {

  AlbumCoverLoaderOptions cover_options(AlbumCoverLoaderOptions::Option::ScaledImage | AlbumCoverLoaderOptions::Option::PadScaledImage);
  cover_options.types = cover_types_;
  cover_options.desired_scaled_size = QSize(kSmallImageSize, kSmallImageSize);
  cover_options.device_pixel_ratio = devicePixelRatioF();
  summary_cover_art_id_ = albumcover_loader_->LoadImageAsync(cover_options, song);

  summary_text_ = u"<p><b>"_s + song.PrettyTitleWithArtist().toHtmlEscaped() + u"</b></p>"_s;
  ui_->summary->setText(summary_text_);

  ui_->length->setText(Utilities::PrettyTimeNanosec(song.length_nanosec()));

  SetText(ui_->samplerate, song.samplerate(), u"Hz"_s);
  SetText(ui_->bitdepth, song.bitdepth(), u"Bit"_s);
  SetText(ui_->bitrate, song.bitrate(), tr("kbps"));
  ui_->ebur128_integrated_loudness->setText(song.Ebur128LoudnessLUFSToText());
  ui_->ebur128_loudness_range->setText(song.Ebur128LoudnessRangeLUToText());
  SetDate(ui_->mtime, song.mtime());
  SetDate(ui_->ctime, song.ctime());

  if (song.filesize() == -1) {
    ui_->filesize->setText(tr("Unknown"));
  }
  else {
    ui_->filesize->setText(Utilities::PrettySize(static_cast<quint64>(song.filesize())));
  }

  ui_->filetype->setText(song.TextForFiletype());

  if (song.url().isLocalFile()) {
    ui_->filename->setText(song.url().fileName());
    ui_->path->setText(QFileInfo(QDir::toNativeSeparators(song.url().toLocalFile())).path());
  }
  else {
    ui_->filename->setText(song.url().toString());
    ui_->path->clear();
  }

  ui_->art_embedded->setText(song.art_embedded() ? tr("Yes") : tr("No"));

  if (song.art_manual().isEmpty()) {
    ui_->art_manual->setText(tr("None"));
  }
  else {
    ui_->art_manual->setText(song.art_manual().toString());
  }

  if (song.art_automatic().isEmpty()) {
    ui_->art_automatic->setText(tr("None"));
  }
  else {
    ui_->art_automatic->setText(song.art_automatic().toString());
  }

  ui_->art_unset->setText(song.art_unset() ? tr("Yes") : tr("No"));

}

QString TagEditor::GetArtSummary(const Song &song, const AlbumCoverLoaderResult::Type cover_type) {

  QString summary;

  switch (cover_type) {
    case AlbumCoverLoaderResult::Type::None:
      break;
    case AlbumCoverLoaderResult::Type::Unset:
      summary = tr("Cover is unset.").toHtmlEscaped();
      break;
    case AlbumCoverLoaderResult::Type::Embedded:
      summary = tr("Cover from embedded image.");
      break;
    case AlbumCoverLoaderResult::Type::Manual:
      summary = tr("Cover from %1").arg(song.art_manual().toString()).toHtmlEscaped();
      break;
    case AlbumCoverLoaderResult::Type::Automatic:
      summary = tr("Cover from %1").arg(song.art_automatic().toString()).toHtmlEscaped();
      break;
  }

  if (summary.isEmpty()) {
    summary = tr("Cover art not set").toHtmlEscaped();
  }

  if (!song.is_local_collection_song()) {
    if (!summary.isEmpty()) summary += "<br />"_L1;
    summary = tr("Album cover editing is only available for collection songs.");
  }

  return summary;

}

QString TagEditor::GetArtSummary(const UpdateCoverAction cover_action) {

  switch (cover_action) {
    case UpdateCoverAction::Clear:
      return tr("Cover changed: Will be cleared when saved.").toHtmlEscaped();
    case UpdateCoverAction::Unset:
      return tr("Cover changed: Will be unset when saved.").toHtmlEscaped();
    case UpdateCoverAction::Delete:
      return tr("Cover changed: Will be deleted when saved.").toHtmlEscaped();
    case UpdateCoverAction::New:
      return tr("Cover changed: Will set new when saved.").toHtmlEscaped();
    case UpdateCoverAction::None:
      break;
  }

  return QString();

}

void TagEditor::UpdateStatisticsTab(const Song &song) {

  ui_->playcount->setText(QString::number(song.playcount()));
  ui_->skipcount->setText(QString::number(song.skipcount()));
  ui_->lastplayed->setText(song.lastplayed() <= 0 ? tr("Never") : QDateTime::fromSecsSinceEpoch(song.lastplayed()).toString(QLocale::system().dateTimeFormat(QLocale::LongFormat)));

}

void TagEditor::AlbumCoverLoaded(const quint64 id, const AlbumCoverLoaderResult &result) {

  if (id == summary_cover_art_id_) {
    if (result.success && !result.image_scaled.isNull() && result.type != AlbumCoverLoaderResult::Type::Unset) {
      ui_->summary_art->setPixmap(QPixmap::fromImage(result.image_scaled));
    }
    else {
      ui_->summary_art->setPixmap(QPixmap::fromImage(image_no_cover_thumbnail_));
    }
    if (ui_->song_list->selectionModel()->selectedIndexes().count() > 0) {
      const QModelIndex idx = ui_->song_list->selectionModel()->selectedIndexes().first();
      QString summary = summary_text_;
      summary += "<br />"_L1;
      summary += "<br />"_L1;
      summary += GetArtSummary(data_[idx.row()].current_, result.type);
      ui_->summary->setText(summary);
    }
    summary_cover_art_id_ = 0;
  }
  else if (id == tags_cover_art_id_) {
    if (result.success && !result.image_scaled.isNull() && result.type != AlbumCoverLoaderResult::Type::Unset) {
      ui_->tags_art->setPixmap(QPixmap::fromImage(result.image_scaled));
    }
    else {
      ui_->tags_art->setPixmap(QPixmap::fromImage(image_no_cover_thumbnail_));
    }
    Song first_song;
    UpdateCoverAction cover_action = UpdateCoverAction::None;
    const QModelIndexList indexes = ui_->song_list->selectionModel()->selectedIndexes();
    for (const QModelIndex &idx : indexes) {
      data_[idx.row()].cover_result_ = result.album_cover;
      if (!first_song.is_valid()) {
        first_song = data_.value(idx.row()).current_;
        cover_action = data_.value(idx.row()).cover_action_;
      }
    }
    bool enable_change_art = false;
    if (first_song.is_valid()) {
      QString summary = tags_summary_text_;
      summary += "<br />"_L1;
      summary += "<br />"_L1;
      if (cover_action == UpdateCoverAction::None) {
        summary += GetArtSummary(first_song, result.type);
      }
      else {
        summary += GetArtSummary(cover_action);
      }
      ui_->tags_summary->setText(summary);
      enable_change_art = first_song.is_local_collection_song() && !first_song.effective_albumartist().isEmpty() && !first_song.album().isEmpty();
    }
    tags_cover_art_id_ = 0;
    album_cover_choice_controller_->show_cover_action()->setEnabled(result.success && result.type != AlbumCoverLoaderResult::Type::Unset);
    album_cover_choice_controller_->cover_to_file_action()->setEnabled(result.success && result.type != AlbumCoverLoaderResult::Type::Unset);
    album_cover_choice_controller_->delete_cover_action()->setEnabled(enable_change_art && result.success && result.type != AlbumCoverLoaderResult::Type::Unset);
  }

}

Song *TagEditor::GetFirstSelected() {

  const QModelIndexList sel = ui_->song_list->selectionModel()->selectedIndexes();
  if (sel.isEmpty()) return nullptr;
  return &data_[sel.first().row()].current_;

}

void TagEditor::LoadCoverFromFile() {

  Song *song = GetFirstSelected();
  if (!song) return;

  const AlbumCoverImageResult result = album_cover_choice_controller_->LoadImageFromFile(*song);
  if (result.is_valid()) UpdateCover(UpdateCoverAction::New, result);

}

void TagEditor::SaveCoverToFile() {

  if (ui_->song_list->selectionModel()->selectedIndexes().isEmpty()) return;

  const Data first_data = data_.value(ui_->song_list->selectionModel()->selectedIndexes().first().row());
  album_cover_choice_controller_->SaveCoverToFileManual(first_data.current_, first_data.cover_result_);

}

void TagEditor::LoadCoverFromURL() {

  if (ui_->song_list->selectionModel()->selectedIndexes().isEmpty()) return;

  const AlbumCoverImageResult result = album_cover_choice_controller_->LoadImageFromURL();
  if (result.is_valid()) UpdateCover(UpdateCoverAction::New, result);

}

void TagEditor::SearchForCover() {

  Song *song = GetFirstSelected();
  if (!song) return;

  const AlbumCoverImageResult result = album_cover_choice_controller_->SearchForImage(*song);
  if (result.is_valid()) UpdateCover(UpdateCoverAction::New, result);

}

void TagEditor::UnsetCover() {

  Song *song = GetFirstSelected();
  if (!song) return;

  song->set_art_embedded(false);
  song->clear_art_automatic();
  song->clear_art_manual();
  song->set_art_unset(true);

  UpdateCover(UpdateCoverAction::Unset);

}

void TagEditor::ClearCover() {

  Song *song = GetFirstSelected();
  if (!song) return;

  song->set_art_embedded(false);
  song->clear_art_automatic();
  song->clear_art_manual();
  song->set_art_unset(false);

  UpdateCover(UpdateCoverAction::Clear);

}

void TagEditor::DeleteCover() {

  // The cover files of the songs when the tag editor was opened are deleted when saving, these can be the user's own images.
  const QList<int> rows = CoverUpdateRows();
  SongList songs;
  songs.reserve(rows.count());
  for (const int row : rows) {
    songs << data_.value(row).original_;
  }
  // The covers of these songs are deleted when saving too.
  SongList other_deleted_songs;
  for (const Data &tag_data : std::as_const(data_)) {
    if (tag_data.cover_action_ == UpdateCoverAction::Delete) other_deleted_songs << tag_data.original_;
  }
  const quint64 asked_songs_generation = songs_generation();
  const std::optional<ConfirmedCoverFiles> confirmed_files = album_cover_choice_controller_->ConfirmDeleteCover(songs, other_deleted_songs);
  if (!confirmed_files) return;

  // The songs were replaced while the user was asked, the rows are other songs now.
  if (songs_generation() != asked_songs_generation) return;

  // A file which didn't exist when the user was asked, or which changed since, is not deleted when saving.
  for (const int row : rows) {
    data_[row].cover_delete_confirmed_files_ = *confirmed_files;
  }

  UpdateCover(rows, UpdateCoverAction::Delete);

}

void TagEditor::ShowCover() {

  if (ui_->song_list->selectionModel()->selectedIndexes().isEmpty()) return;
  const Data first_data = data_.value(ui_->song_list->selectionModel()->selectedIndexes().first().row());
  album_cover_choice_controller_->ShowCover(first_data.current_, first_data.cover_result_.image);

}

// Returns the rows of the selected songs, and the songs of the disc when the selected songs are from one disc of an album, since the cover is for the disc.
QList<int> TagEditor::CoverUpdateRows() const {

  QList<int> rows;
  const QModelIndexList indexes = ui_->song_list->selectionModel()->selectedIndexes();
  if (indexes.isEmpty()) return rows;

  const Song first_song = data_.value(indexes.first().row()).current_;
  const QString artist = first_song.collection_albumartist();
  const QString album = first_song.album();
  bool same_disc = !album.isEmpty() && !first_song.effective_albumartist().isEmpty();

  for (const QModelIndex &idx : indexes) {
    rows << idx.row();
    if (artist != data_.value(idx.row()).current_.collection_albumartist() || album != data_.value(idx.row()).current_.album() || !first_song.IsOnSameDisc(data_.value(idx.row()).current_)) {
      same_disc = false;
    }
  }

  // Now check if we have any other songs cached that share that artist, album and disc (and would therefore be changed as well)
  // The selected rows are included again, which changes nothing.
  if (same_disc) {
    for (int i = 0; i < data_.count(); ++i) {
      if (data_[i].current_.collection_albumartist() == artist && data_[i].current_.album() == album && data_[i].current_.IsOnSameDisc(first_song)) {
        rows << i;
      }
    }
  }

  return rows;

}

void TagEditor::UpdateCover(const UpdateCoverAction cover_action, const AlbumCoverImageResult &cover_result) {

  UpdateCover(CoverUpdateRows(), cover_action, cover_result);

}

void TagEditor::UpdateCover(const QList<int> &rows, const UpdateCoverAction cover_action, const AlbumCoverImageResult &cover_result) {

  if (rows.isEmpty()) return;

  for (const int row : rows) {
    Data &ref = data_[row];
    ref.cover_action_ = cover_action;
    ref.cover_result_ = cover_result;
    if (cover_action == UpdateCoverAction::New) {
      ref.current_.clear_art_manual();
      ref.current_.set_art_unset(false);
    }
    else if (cover_action == UpdateCoverAction::Unset) {
      ref.current_.set_art_unset(true);
    }
    else if (cover_action == UpdateCoverAction::Clear || cover_action == UpdateCoverAction::Delete) {
      ref.current_.set_art_embedded(false);
      ref.current_.clear_art_manual();
      ref.current_.clear_art_automatic();
      ref.current_.set_art_unset(false);
    }
  }

  // The first row is the first selected song.
  UpdateSummaryTab(data_[rows.first()].current_);
  SelectionChanged();

}

// Restores the cover of the song when saving the new cover failed, or a cover file to delete changed, the cover is not changed.
void TagEditor::RestoreOriginalCover(Data &tag_data) {

  // UpdateCover() changed the cover when it was chosen, also a cover cleared or unset before choosing the new cover, so all of the cover is restored.
  tag_data.current_.set_art_embedded(tag_data.original_.art_embedded());
  tag_data.current_.set_art_automatic(tag_data.original_.art_automatic());
  // Setting another automatic cover clears its modification time, and the collection watcher handles a changed modification time as a changed cover.
  tag_data.current_.set_art_automatic_mtime(tag_data.original_.art_automatic_mtime());
  tag_data.current_.set_art_manual(tag_data.original_.art_manual());
  tag_data.current_.set_art_unset(tag_data.original_.art_unset());
  // The cover is not changed, so writing the other tags must not handle it as a new cover either.
  tag_data.cover_action_ = UpdateCoverAction::None;

}

void TagEditor::Save() {

  // A cover file which changed or was created since the user confirmed deleting the cover is another cover.
  // Songs can share a cover file, so the covers of all songs are checked before deleting any of them, and none of them are deleted when one of the files changed.
  QList<std::pair<Song, ConfirmedCoverFiles>> delete_cover_songs;
  for (const Data &tag_data : std::as_const(data_)) {
    if (tag_data.cover_action_ == UpdateCoverAction::Delete) {
      delete_cover_songs << std::make_pair(tag_data.original_, tag_data.cover_delete_confirmed_files_);
    }
  }
  const bool delete_covers = delete_cover_songs.isEmpty() || album_cover_choice_controller_->CanDeleteCovers(delete_cover_songs);
  QList<bool> cover_delete_restored(data_.count(), false);
  QList<QUrl> deleted_cover_song_urls;
  for (const std::pair<Song, ConfirmedCoverFiles> &delete_cover_song : std::as_const(delete_cover_songs)) {
    deleted_cover_song_urls << delete_cover_song.first.url();
  }
  // The covers in the cache are found before any cover file is deleted, since a cover still used by another song is kept.
  QList<QList<QUrl>> deleted_cover_urls(data_.count());
  bool delete_cover_files = false;
  for (int i = 0; i < data_.count(); ++i) {
    Data &tag_data = data_[i];
    if (tag_data.cover_action_ != UpdateCoverAction::Delete) continue;
    if (!delete_covers) {
      RestoreOriginalCover(tag_data);
      cover_delete_restored[i] = true;
      continue;
    }
    deleted_cover_urls[i] << tag_data.original_.art_automatic() << tag_data.original_.art_manual() << album_cover_choice_controller_->ReplacedCoversInCache(tag_data.original_, deleted_cover_song_urls);
    for (const QUrl &url : std::as_const(deleted_cover_urls[i])) {
      if (url.isValid() && url.isLocalFile()) delete_cover_files = true;
    }
  }

  // If embedded album cover is selected, and it isn't saved to the tags, then save it even if no action was done.
  // A cover which was kept because a cover file changed since the user confirmed deleting it is not changed either.
  // This is decided before the cover files are deleted, songs of another album can share a cover file which is deleted, the tags are written later.
  // When cover files are deleted, the images to embed are read before, a shared cover file can also have another path, like through a symbolic link.
  QList<QString> embedded_cover_from_files(data_.count());
  QList<QByteArray> embedded_cover_data(data_.count());
  QHash<QString, QByteArray> cover_files_data;
  for (int i = 0; i < data_.count(); ++i) {
    Data &tag_data = data_[i];
    if (!ui_->checkbox_embedded_cover->isChecked() || cover_delete_restored.value(i) || tag_data.cover_action_ != UpdateCoverAction::None || tag_data.original_.art_embedded() || !tag_data.original_.save_embedded_cover_supported()) continue;
    if (tag_data.original_.art_manual_is_valid()) {
      embedded_cover_from_files[i] = tag_data.original_.art_manual().toLocalFile();
    }
    else if (tag_data.original_.art_automatic_is_valid()) {
      embedded_cover_from_files[i] = tag_data.original_.art_automatic().toLocalFile();
    }
    else {
      continue;
    }
    const QString &filename = embedded_cover_from_files.at(i);
    if (delete_cover_files) {
      if (!cover_files_data.contains(filename)) {
        QFile file(filename);
        cover_files_data.insert(filename, file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray());
      }
      embedded_cover_data[i] = cover_files_data.value(filename);
      if (embedded_cover_data.at(i).isEmpty()) {
        qLog(Error) << "Could not read cover file" << filename << "to embed it in" << tag_data.original_.url();
        embedded_cover_from_files[i].clear();
        continue;
      }
    }
    tag_data.cover_action_ = UpdateCoverAction::New;
  }

  // The cover files are deleted right after checking them, before any new cover is saved, a new cover can be saved to a file which is deleted, like a cover file in the album directory shared by two albums.
  // Each file is checked again right before deleting it, it can still change while checking the other files.
  // A cover file which changed, or which could not be deleted, is kept, and the songs keep it as cover.
  QSet<QString> cover_files_handled;
  QSet<QString> cover_files_kept;
  for (int i = 0; i < data_.count(); ++i) {
    Data &tag_data = data_[i];
    if (tag_data.cover_action_ != UpdateCoverAction::Delete) continue;
    for (const QUrl &url : std::as_const(deleted_cover_urls[i])) {
      if (!url.isValid() || !url.isLocalFile()) continue;
      const QString filename = url.toLocalFile();
      // The file is kept for the other discs using it.
      if (tag_data.cover_delete_confirmed_files_.is_shared(filename)) continue;
      if (cover_files_handled.contains(filename)) continue;
      cover_files_handled << filename;
      if (!QFile::exists(filename)) continue;
      if (!AlbumCoverChoiceController::CanDeleteCoverFile(tag_data.original_.source(), filename, tag_data.cover_delete_confirmed_files_)) {
        qLog(Warning) << "Not deleting cover file" << filename << "which changed since the user confirmed deleting it";
        Q_EMIT Error(tr("The cover file %1 was not deleted, it changed since you confirmed deleting it.").arg(filename));
        cover_files_kept << filename;
        continue;
      }
      QFile file(filename);
      if (!file.remove()) {
        qLog(Error) << "Failed to delete cover file" << filename << file.errorString();
        Q_EMIT Error(tr("Failed to delete cover file %1: %2").arg(filename, file.errorString()));
        cover_files_kept << filename;
      }
    }
  }
  const auto cover_file_kept = [&cover_files_kept](const QUrl &url) { return url.isValid() && url.isLocalFile() && cover_files_kept.contains(url.toLocalFile()); };

  // The covers saved to each cover file, the discs of an album can have different covers with the same cover file path.
  struct SavedCover {
    QString filepath;
    AlbumCoverImageResult cover_result;
    QUrl cover_url;
  };
  QList<SavedCover> saved_covers;

  for (int i = 0; i < data_.count(); ++i) {
    Data &ref = data_[i];

    const QString embedded_cover_from_file = embedded_cover_from_files.value(i);

    // Updates the lyrics storage and writes the LRC file.
    bool lyrics_changed = false;
    bool synced_lyrics_changed = false;
    PrepareLyricsForSave(ref, lyrics_changed, synced_lyrics_changed);

    // Lyrics are only written to the tags when they are stored there, otherwise changing them alone does not require writing the tags.
    Song song_without_lyrics(ref.current_);
    song_without_lyrics.set_lyrics(ref.original_.lyrics());
    song_without_lyrics.set_synced_lyrics(ref.original_.synced_lyrics());
    const bool save_lyrics_tags = lyrics_changed && ref.current_.lyrics_storage_type() == Song::StorageType::Tag;
    const bool save_synced_lyrics_tags = synced_lyrics_changed && ref.current_.synced_lyrics_storage_type() == Song::StorageType::Tag;

    // MP4 files can only have an integer BPM.
    if (ref.current_.filetype() == Song::FileType::MP4 && ref.current_.bpm() > 0) {
      ref.current_.set_bpm(static_cast<float>(qMax(1, qRound(ref.current_.bpm()))));
    }

    // The mood and BPM are written separately, so the other tags are not written again when only they were changed.
    song_without_lyrics.set_mood(ref.original_.mood());
    song_without_lyrics.set_bpm(ref.original_.bpm());
    const bool save_mood = ref.current_.mood() != ref.original_.mood();
    const bool save_bpm = ref.current_.bpm() != ref.original_.bpm();

    const bool save_tags = !song_without_lyrics.IsMetadataEqual(ref.original_) || save_lyrics_tags || save_synced_lyrics_tags;
    const bool save_rating = !ref.current_.IsRatingEqual(ref.original_);
    const bool save_playcount = ref.current_.playcount() == 0 && ref.current_.skipcount() == 0 && ref.current_.lastplayed() == -1 && !ref.current_.IsPlayStatisticsEqual(ref.original_);
    // The checkbox is from the selected song, deleting the cover also changes the other songs of the album, so the embedded cover of each song is deleted when the song has one.
    const bool save_embedded_cover = ref.cover_action_ == UpdateCoverAction::Delete ? ref.original_.art_embedded() && ref.original_.save_embedded_cover_supported() : ref.cover_action_ != UpdateCoverAction::None && ui_->checkbox_embedded_cover->isChecked() && ref.original_.save_embedded_cover_supported();

    if (ref.cover_action_ != UpdateCoverAction::None) {
      switch (ref.cover_action_) {
        case UpdateCoverAction::None:
          break;
        case UpdateCoverAction::New:{
          if ((!ref.current_.effective_albumartist().isEmpty() && !ref.current_.album().isEmpty()) &&
              (!ui_->checkbox_embedded_cover->isChecked() || !ref.original_.save_embedded_cover_supported())) {
            QUrl cover_url;
            if (!ref.cover_result_.cover_url.isEmpty() && ref.cover_result_.cover_url.isLocalFile() && QFile::exists(ref.cover_result_.cover_url.toLocalFile())) {
              cover_url = ref.cover_result_.cover_url;
            }
            else {
              // Songs with the same cover and cover file, like the songs of a disc, share the cover, so it's only saved once.
              const QString cover_filepath = album_cover_choice_controller_->CoverFilePath(ref.current_, ref.cover_result_.cover_url);
              for (const SavedCover &saved_cover : std::as_const(saved_covers)) {
                if (saved_cover.filepath == cover_filepath && IsSameCoverResult(saved_cover.cover_result, ref.cover_result_)) {
                  cover_url = saved_cover.cover_url;
                  break;
                }
              }
              if (!cover_url.isValid()) {
                cover_url = album_cover_choice_controller_->SaveCoverToFileAutomatic(ref.current_, ref.cover_result_);
                if (cover_url.isValid()) {
                  saved_covers << SavedCover{cover_filepath, ref.cover_result_, cover_url};
                }
              }
            }
            if (cover_url.isValid()) {
              ref.current_.set_art_manual(cover_url);
              ref.current_.set_art_unset(false);
            }
            else {
              // Saving the cover failed, so restore the existing cover instead of clearing it.
              RestoreOriginalCover(ref);
            }
          }
          break;
        }
        case UpdateCoverAction::Unset:
          ref.current_.set_art_embedded(false);
          ref.current_.clear_art_manual();
          ref.current_.clear_art_automatic();
          ref.current_.set_art_unset(true);
          break;
        case UpdateCoverAction::Clear:
          ref.current_.set_art_embedded(false);
          ref.current_.clear_art_manual();
          ref.current_.clear_art_automatic();
          ref.current_.set_art_unset(false);
          break;
        case UpdateCoverAction::Delete:{
          // The cover files were deleted before saving, the songs keep the cover files which were kept.
          ref.current_.set_art_embedded(false);
          if (cover_file_kept(ref.original_.art_automatic())) {
            ref.current_.set_art_automatic(ref.original_.art_automatic());
            ref.current_.set_art_automatic_mtime(ref.original_.art_automatic_mtime());
          }
          else {
            ref.current_.clear_art_automatic();
          }
          if (cover_file_kept(ref.original_.art_manual())) {
            ref.current_.set_art_manual(ref.original_.art_manual());
          }
          else {
            ref.current_.clear_art_manual();
          }
          ref.current_.set_art_unset(false);
          break;
        }
      }
    }

    if (save_tags || save_mood || save_bpm || save_playcount || save_rating || save_embedded_cover) {
      // For streaming tracks, skip tag writing since there's no local file.
      // The metadata will be applied directly to the playlist item in MainWindow::TagEditorAccepted.
      if (ref.current_.is_stream()) {
        continue;
      }

      // Not to confuse the collection model.
      if (ref.current_.track() <= 0) { ref.current_.set_track(-1); }
      if (ref.current_.disc() <= 0) { ref.current_.set_disc(-1); }
      if (ref.current_.year() <= 0) { ref.current_.set_year(-1); }
      if (ref.current_.originalyear() <= 0) { ref.current_.set_originalyear(-1); }
      if (ref.current_.lastplayed() <= 0) { ref.current_.set_lastplayed(-1); }
      ++save_tag_pending_;
      SaveTagCoverData save_tag_cover_data;
      // The cover is not changed when saving it failed, or a cover file to delete changed.
      bool write_embedded_cover = save_embedded_cover && ref.cover_action_ != UpdateCoverAction::None;
      if (save_embedded_cover && ref.cover_action_ == UpdateCoverAction::New) {
        if (!ref.cover_result_.image_data.isEmpty()) {
          save_tag_cover_data.cover_data = ref.cover_result_.image_data;
          save_tag_cover_data.cover_mimetype = ref.cover_result_.mime_type;
        }
        else if (!ref.cover_result_.image.isNull()) {
          // Empty cover data removes the embedded cover, so an image without its data, like an image dropped on the cover, is encoded, otherwise the existing embedded cover would be removed instead.
          save_tag_cover_data.cover_data = ImageUtils::SaveImageToJpegData(ref.cover_result_.image, ImageUtils::kCoverJpegQuality);
          save_tag_cover_data.cover_mimetype = u"image/jpeg"_s;
          if (save_tag_cover_data.cover_data.isEmpty()) {
            qLog(Error) << "Could not encode the cover image for" << ref.current_.url();
            // The existing embedded cover is kept, the cover is not changed.
            write_embedded_cover = false;
            RestoreOriginalCover(ref);
          }
        }
        else if (!embedded_cover_data.value(i).isEmpty()) {
          // The cover file was deleted, the image was read before.
          save_tag_cover_data.cover_data = embedded_cover_data.value(i);
          save_tag_cover_data.cover_mimetype = Utilities::MimeTypeFromData(save_tag_cover_data.cover_data);
        }
        else if (!embedded_cover_from_file.isEmpty()) {
          save_tag_cover_data.cover_filename = embedded_cover_from_file;
        }
      }

      // Determine ID3v2 version based on user selection
      TagID3v2Version tag_id3v2_version = TagID3v2Version::Default;
      if (ref.current_.filetype() == Song::FileType::MPEG || ref.current_.filetype() == Song::FileType::WAV || ref.current_.filetype() == Song::FileType::AIFF) {
        tag_id3v2_version = ui_->combobox_id3v2_version->currentIndex() == kComboBoxIndex_ID3v2_3 ? TagID3v2Version::V3 : TagID3v2Version::V4;
      }

      TaggerClient::SaveOptions save_tags_options;
      if (save_tags) {
        save_tags_options |= TaggerClient::SaveOption::Tags;
      }
      if (save_mood) {
        save_tags_options |= TaggerClient::SaveOption::Mood;
      }
      if (save_bpm) {
        save_tags_options |= TaggerClient::SaveOption::BPM;
      }
      if (save_playcount) {
        save_tags_options |= TaggerClient::SaveOption::Playcount;
      }
      if (save_rating) {
        save_tags_options |= TaggerClient::SaveOption::Rating;
      }
      if (write_embedded_cover) {
        save_tags_options |= TaggerClient::SaveOption::Cover;
      }
      // Lyrics saved to the database or an LRC file do not depend on writing the tags, so they are still saved to the collection if writing the tags fails.
      Song song_lyrics_not_in_tags;
      if ((lyrics_changed && ref.current_.lyrics_storage_type() != Song::StorageType::Tag) || (synced_lyrics_changed && ref.current_.synced_lyrics_storage_type() != Song::StorageType::Tag)) {
        song_lyrics_not_in_tags = ref.original_;
        if (lyrics_changed && ref.current_.lyrics_storage_type() != Song::StorageType::Tag) {
          song_lyrics_not_in_tags.set_lyrics(ref.current_.lyrics());
          song_lyrics_not_in_tags.set_lyrics_storage_type(ref.current_.lyrics_storage_type());
        }
        if (synced_lyrics_changed && ref.current_.synced_lyrics_storage_type() != Song::StorageType::Tag) {
          song_lyrics_not_in_tags.set_synced_lyrics(ref.current_.synced_lyrics());
          song_lyrics_not_in_tags.set_synced_lyrics_storage_type(ref.current_.synced_lyrics_storage_type());
          song_lyrics_not_in_tags.set_lrc_mtime(ref.current_.lrc_mtime());
        }
      }

      TaggerReplyPtr reply = tagger_client_->WriteFileAsync(ref.current_.url().toLocalFile(), ref.current_, save_tags_options, save_tag_cover_data, tag_id3v2_version);
      SharedPtr<QMetaObject::Connection> connection = make_shared<QMetaObject::Connection>();
      *connection = QObject::connect(&*reply, &TaggerReply::Finished, this, [this, reply, i, ref, write_embedded_cover, save_lyrics_tags, save_synced_lyrics_tags, song_lyrics_not_in_tags, connection]() {
        // The lyrics stored in the tags were not saved when writing the tags failed.
        if (!reply->success()) {
          RevertLyrics(i, save_lyrics_tags, save_synced_lyrics_tags);
        }
        SongSaveTagsComplete(reply, ref.current_.url().toLocalFile(), ref.current_, ref.cover_action_, write_embedded_cover, song_lyrics_not_in_tags);
        QObject::disconnect(*connection);
      }, Qt::QueuedConnection);
    }
    // If the cover was changed, but no tags written, make sure to update the collection.
    else if (ref.cover_action_ != UpdateCoverAction::None && !ref.current_.effective_albumartist().isEmpty() && !ref.current_.album().isEmpty()) {
      if (ref.current_.is_local_collection_song()) {
        collection_songs_.insert(ref.current_.id(), ref.current_);
      }
      if (ref.current_ == current_albumcover_loader_->last_song()) {
        current_albumcover_loader_->LoadAlbumCover(ref.current_);
      }
    }

    // Lyrics stored in the database or in an LRC file still need the collection to be updated when nothing was written to the tags.
    if (!(save_tags || save_mood || save_bpm || save_playcount || save_rating || save_embedded_cover) && (lyrics_changed || synced_lyrics_changed) && ref.current_.is_local_collection_song()) {
      collection_songs_.insert(ref.current_.id(), ref.current_);
    }

  }

  if (save_tag_pending_ <= 0) SaveDataFinished();

}

void TagEditor::ResetPlayStatistics() {

  const QModelIndexList idx_list = ui_->song_list->selectionModel()->selectedIndexes();
  if (idx_list.isEmpty()) return;

  Song *song = &data_[idx_list.first().row()].current_;
  if (!song->is_valid()) return;

  if (QMessageBox::question(this, tr("Reset song play statistics"), tr("Are you sure you want to reset this song's play statistics?"), QMessageBox::Reset, QMessageBox::Cancel) != QMessageBox::Reset) {
    return;
  }

  song->set_playcount(0);
  song->set_skipcount(0);
  song->set_lastplayed(-1);

  UpdateStatisticsTab(*song);

}

void TagEditor::SongRated(const float rating) {

  const QModelIndexList indexes = ui_->song_list->selectionModel()->selectedIndexes();
  if (indexes.isEmpty()) return;

  for (const QModelIndex &idx : indexes) {
    if (!data_[idx.row()].current_.is_valid()) continue;
    data_[idx.row()].current_.set_rating(rating);
  }

}

void TagEditor::FetchTag() {

#ifdef HAVE_TAGFETCHER

  const QModelIndexList sel = ui_->song_list->selectionModel()->selectedIndexes();

  SongList songs;

  for (const QModelIndex &idx : sel) {
    const Song song = data_.value(idx.row()).original_;
    if (!song.is_valid()) {
      continue;
    }
    // The same song can be in several rows, the result is applied to all of them, so it is only fetched once.
    if (std::any_of(songs.cbegin(), songs.cend(), [&song](const Song &fetch_song) { return fetch_song.url() == song.url() && fetch_song.beginning_nanosec() == song.beginning_nanosec(); })) {
      continue;
    }
    songs << song;
  }

  if (songs.isEmpty()) return;

  results_dialog_->Init(songs);
  tag_fetcher_->StartFetch(songs);

  results_dialog_->show();

#endif

}

void TagEditor::FetchTagSongChosen(const Song &original_song, const Song &new_metadata) {

#ifdef HAVE_TAGFETCHER

  const QUrl url = original_song.url();

  // The song is found by its URL, not the local filename, which is empty for all streams, and by where it begins in the file, for songs of a CUE sheet.
  // The same song can be in several rows, the result is applied to all of them, otherwise saving another row writes the old values back.
  bool found = false;
  bool selected = false;
  const QModelIndexList sel = ui_->song_list->selectionModel()->selectedIndexes();
  for (int row = 0; row < data_.count(); ++row) {
    Data &tag_data = data_[row];
    if (tag_data.original_.url() != url || tag_data.original_.beginning_nanosec() != original_song.beginning_nanosec()) continue;
    found = true;
    tag_data.current_.set_title(new_metadata.title());
    tag_data.current_.set_artist(new_metadata.artist());
    tag_data.current_.set_album(new_metadata.album());
    tag_data.current_.set_track(new_metadata.track());
    tag_data.current_.set_year(new_metadata.year());
    if (std::any_of(sel.cbegin(), sel.cend(), [row](const QModelIndex &idx) { return idx.row() == row; })) {
      selected = true;
    }
  }

  if (!found) {
    qLog(Warning) << "Could not find song with URL" << url;
    return;
  }

  // The values shown are updated when one of the rows is selected.
  if (selected) {
    UpdateUI(sel);
  }

#else
  Q_UNUSED(original_song)
  Q_UNUSED(new_metadata)
#endif

}

void TagEditor::SongSaveTagsComplete(TaggerReplyPtr reply, const QString &filename, Song song, const UpdateCoverAction cover_action, const bool cover_saved_to_tags, const Song &song_lyrics_not_in_tags) {

  SongSaveTagsFinished(reply->success(), reply->error(), filename, song, cover_action, cover_saved_to_tags, song_lyrics_not_in_tags);

}

// Updates the cover of the saved song, then the collection is updated when all songs are saved.
// The cover action only changes the cover of the song when the cover was saved to the tags, otherwise the cover was already set on the song when saving.
void TagEditor::SongSaveTagsFinished(const bool success, const QString &error, const QString &filename, Song song, const UpdateCoverAction cover_action, const bool cover_saved_to_tags, const Song &song_lyrics_not_in_tags) {

  if (success) {
    if (song.is_local_collection_song()) {
      if (collection_songs_.contains(song.id())) {
        Song old_song = collection_songs_.take(song.id());
        song.set_art_automatic(old_song.art_automatic());
        song.set_art_manual(old_song.art_manual());
      }
      // A cover which wasn't written to the tags, like a new cover saved to a file, was already set on the song when saving.
      const UpdateCoverAction tags_cover_action = cover_saved_to_tags ? cover_action : UpdateCoverAction::None;
      switch (tags_cover_action) {
        case UpdateCoverAction::None:
          break;
        case UpdateCoverAction::New:
          song.clear_art_manual();
          song.set_art_embedded(true);
          break;
        case UpdateCoverAction::Clear:
        case UpdateCoverAction::Delete:
          song.set_art_embedded(false);
          break;
        case UpdateCoverAction::Unset:
          song.set_art_embedded(false);
          song.set_art_unset(true);
          break;
      }
    }
    if (cover_action != UpdateCoverAction::None && song == current_albumcover_loader_->last_song()) {
      current_albumcover_loader_->LoadAlbumCover(song);
    }
  }

  // Updates the collection when all songs are saved.
  SongSaveFinished(success, error, filename, song, song_lyrics_not_in_tags);

}
