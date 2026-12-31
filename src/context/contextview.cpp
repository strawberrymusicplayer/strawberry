/*
 * Strawberry Music Player
 * Copyright 2013-2026, Jonas Kvinge <jonas@jkvinge.net>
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
#include <optional>
#include <algorithm>
#include <iterator>

#include <QtGlobal>
#include <QObject>
#include <QWidget>
#include <QList>
#include <QVariant>
#include <QString>
#include <QStringList>
#include <QImage>
#include <QFont>
#include <QSize>
#include <QSizePolicy>
#include <QMenu>
#include <QAction>
#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QCoreApplication>
#include <QMouseEvent>
#include <QCursor>
#include <QScrollBar>
#include <QFontDatabase>
#include <QVBoxLayout>
#include <QGridLayout>
#include <QStackedWidget>
#include <QScrollArea>
#include <QSpacerItem>
#include <QLabel>
#include <QTextEdit>
#include <QSettings>
#include <QContextMenuEvent>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QShowEvent>
#include <QHideEvent>
#include <QTimer>
#include <QPropertyAnimation>
#include <QEasingCurve>
#include <QTextDocument>
#include <QTextCursor>
#include <QTextBlock>
#include <QTextCharFormat>

#include "core/song.h"
#include "core/iconloader.h"
#include "core/settings.h"
#include "core/player.h"
#include "playlist/playlistitem.h"
#include "engine/enginebase.h"
#include "utilities/colorutils.h"
#include "utilities/strutils.h"
#include "utilities/timeutils.h"
#include "utilities/lrcutils.h"
#include "widgets/resizabletextedit.h"
#include "collection/collectionview.h"
#include "covermanager/albumcoverchoicecontroller.h"
#include "lyrics/lyricsfetcher.h"
#include "lyrics/lyricssearchresult.h"
#include "lyrics/lyricstranslationclient.h"
#include "constants/contextsettings.h"
#include "constants/timeconstants.h"

#include "contextview.h"
#include "contextalbum.h"

using namespace Qt::Literals::StringLiterals;

namespace {

constexpr qint64 kSyncedLyricsMaxUpdateTimeMs = 250;
constexpr int kScrollDelayMs = 50;
constexpr int kScrollDurationMs = 300;
constexpr qint64 kManualScrollPauseMs = 5000;

constexpr char kSongCount[] = QT_TRANSLATE_N_NOOP("ContextView", "%n song(s)");
constexpr char kArtistCount[] = QT_TRANSLATE_N_NOOP("ContextView", "%n artist(s)");
constexpr char kAlbumCount[] = QT_TRANSLATE_N_NOOP("ContextView", "%n album(s)");

QString CountText(const char *source_text, const int count, const QString &english_singular, const QString &english_plural) {

  const QString text = QCoreApplication::translate("ContextView", source_text, nullptr, count);
  if (text != QString::fromLatin1(source_text).replace("%n"_L1, QString::number(count))) return text;

  return (count == 1 ? english_singular : english_plural).arg(count);

}

}  // namespace

ContextView::ContextView(QWidget *parent)
    : QWidget(parent),
      collectionview_(nullptr),
      album_cover_choice_controller_(nullptr),
      lyrics_fetcher_(nullptr),
      lyrics_translation_client_(nullptr),
      timer_synced_lyrics_(new QTimer(this)),
      timer_scroll_(new QTimer(this)),
      animation_scroll_(nullptr),
      synced_lyrics_scroll_(ContextSettings::kDefaultSyncedLyricsScroll),
      menu_options_(new QMenu(this)),
      action_show_album_(nullptr),
      action_show_data_(nullptr),
      action_show_lyrics_(nullptr),
      action_search_lyrics_(nullptr),
      menu_playing_(new QMenu(this)),
      action_edit_lyrics_(nullptr),
      layout_container_(new QVBoxLayout()),
      widget_scrollarea_(new QWidget(this)),
      layout_scrollarea_(new QVBoxLayout()),
      scrollarea_(new QScrollArea(this)),
      textedit_top_(new ResizableTextEdit(this)),
      widget_album_(new ContextAlbum(this)),
      widget_stacked_(new QStackedWidget(this)),
      widget_stop_(new QWidget(this)),
      widget_play_(new QWidget(this)),
      layout_stop_(new QVBoxLayout()),
      layout_play_(new QVBoxLayout()),
      label_stop_summary_(new QLabel(this)),
      widget_play_data_(new QWidget(this)),
      layout_play_data_(new QGridLayout()),
      textedit_play_lyrics_(new ResizableTextEdit(this)),
      spacer_play_data_(new QSpacerItem(20, 20, QSizePolicy::Fixed, QSizePolicy::Fixed)),
      label_filetype_title_(new QLabel(this)),
      label_length_title_(new QLabel(this)),
      label_samplerate_title_(new QLabel(this)),
      label_bitdepth_title_(new QLabel(this)),
      label_bitrate_title_(new QLabel(this)),
      label_filetype_(new QLabel(this)),
      label_length_(new QLabel(this)),
      label_samplerate_(new QLabel(this)),
      label_bitdepth_(new QLabel(this)),
      label_bitrate_(new QLabel(this)),
      lyrics_tried_(false),
      lyrics_id_(-1),
      synced_lyrics_enabled_(ContextSettings::kDefaultSyncedLyrics),
      synced_lyrics_click_to_seek_(ContextSettings::kDefaultSyncedLyricsClickToSeek),
      synced_lyrics_line_(-1),
      synced_lyrics_offset_msec_(0) {

  setLayout(layout_container_);

  // A cover image can be dropped on the view to save it for the song playing.
  setAcceptDrops(true);

  layout_container_->setObjectName(u"context-layout-container"_s);
  layout_container_->setContentsMargins(0, 0, 0, 0);
  layout_container_->addWidget(scrollarea_);

  scrollarea_->setObjectName(u"context-scrollarea"_s);
  scrollarea_->setWidgetResizable(true);
  scrollarea_->setWidget(widget_scrollarea_);
  scrollarea_->setContentsMargins(0, 0, 0, 0);
  scrollarea_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  scrollarea_->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);

  widget_scrollarea_->setObjectName(u"context-widget-scrollarea"_s);
  widget_scrollarea_->setLayout(layout_scrollarea_);
  widget_scrollarea_->setContentsMargins(0, 0, 0, 0);

  textedit_top_->setReadOnly(true);
  textedit_top_->setFrameShape(QFrame::NoFrame);

  layout_scrollarea_->setObjectName(u"context-layout-scrollarea"_s);
  layout_scrollarea_->setContentsMargins(15, 15, 15, 15);
  layout_scrollarea_->addWidget(textedit_top_);
  layout_scrollarea_->addWidget(widget_album_);
  layout_scrollarea_->addWidget(widget_stacked_);
  layout_scrollarea_->addSpacerItem(new QSpacerItem(20, 20, QSizePolicy::Expanding, QSizePolicy::Expanding));

  widget_stacked_->setContentsMargins(0, 0, 0, 0);
  widget_stacked_->addWidget(widget_stop_);
  widget_stacked_->addWidget(widget_play_);
  widget_stacked_->setCurrentWidget(widget_stop_);

  widget_stop_->setLayout(layout_stop_);
  widget_stop_->setContentsMargins(0, 0, 0, 0);
  widget_play_->setLayout(layout_play_);
  widget_play_->setContentsMargins(0, 0, 0, 0);

  layout_stop_->setContentsMargins(0, 0, 0, 0);
  layout_play_->setContentsMargins(0, 0, 0, 0);

  // Stopped

  label_stop_summary_->setAlignment(Qt::AlignLeft | Qt::AlignTop);
  label_stop_summary_->setTextFormat(Qt::RichText);

  layout_stop_->setContentsMargins(0, 0, 0, 0);
  layout_stop_->addWidget(label_stop_summary_);

  // Playing

  label_filetype_title_->setText(tr("Filetype"));
  label_length_title_->setText(tr("Length"));
  label_samplerate_title_->setText(tr("Samplerate"));
  label_bitdepth_title_->setText(tr("Bit depth"));
  label_bitrate_title_->setText(tr("Bitrate"));

  label_filetype_title_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  label_length_title_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  label_samplerate_title_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  label_bitdepth_title_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  label_bitrate_title_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

  label_filetype_->setWordWrap(true);
  label_length_->setWordWrap(true);
  label_samplerate_->setWordWrap(true);
  label_bitdepth_->setWordWrap(true);
  label_bitrate_->setWordWrap(true);

  layout_play_data_->setContentsMargins(0, 0, 0, 0);
  layout_play_data_->addWidget(label_filetype_title_, 0, 0);
  layout_play_data_->addWidget(label_filetype_, 0, 1);
  layout_play_data_->addWidget(label_length_title_, 1, 0);
  layout_play_data_->addWidget(label_length_, 1, 1);
  layout_play_data_->addWidget(label_samplerate_title_, 2, 0);
  layout_play_data_->addWidget(label_samplerate_, 2, 1);
  layout_play_data_->addWidget(label_bitdepth_title_, 3, 0);
  layout_play_data_->addWidget(label_bitdepth_, 3, 1);
  layout_play_data_->addWidget(label_bitrate_title_, 4, 0);
  layout_play_data_->addWidget(label_bitrate_, 4, 1);

  widget_play_data_->setLayout(layout_play_data_);

  textedit_play_lyrics_->setReadOnly(true);
  textedit_play_lyrics_->setFrameShape(QFrame::NoFrame);
  // The active synchronized lyrics line is marked by changing the formatting, which should not end up in an undo stack.
  textedit_play_lyrics_->document()->setUndoRedoEnabled(false);
  // The lyrics have their own context menu with the text actions, so editing the lyrics is added to it.
  textedit_play_lyrics_->setContextMenuPolicy(Qt::CustomContextMenu);
  QObject::connect(textedit_play_lyrics_, &QWidget::customContextMenuRequested, this, &ContextView::LyricsContextMenu);
  textedit_play_lyrics_->hide();
  textedit_play_lyrics_->viewport()->installEventFilter(this);
  textedit_play_lyrics_->setMouseTracking(true);
  textedit_play_lyrics_->viewport()->setMouseTracking(true);

  QObject::connect(textedit_play_lyrics_, &QTextEdit::selectionChanged, this, [this]() {
    if (textedit_play_lyrics_->textCursor().hasSelection()) CancelLyricsClick();
  });
  QObject::connect(scrollarea_->verticalScrollBar(), &QScrollBar::valueChanged, this, &ContextView::CancelLyricsClick);
  QObject::connect(textedit_play_lyrics_->verticalScrollBar(), &QScrollBar::valueChanged, this, &ContextView::CancelLyricsClick);
  QObject::connect(textedit_play_lyrics_->horizontalScrollBar(), &QScrollBar::valueChanged, this, &ContextView::CancelLyricsClick);

  layout_play_->setContentsMargins(0, 0, 0, 0);
  layout_play_->addWidget(widget_play_data_);
  layout_play_->addSpacerItem(spacer_play_data_);
  layout_play_->addWidget(textedit_play_lyrics_);
  layout_play_->addSpacerItem(new QSpacerItem(20, 20, QSizePolicy::Expanding, QSizePolicy::Expanding));

  labels_play_ << label_filetype_title_
               << label_length_title_
               << label_samplerate_title_
               << label_bitdepth_title_
               << label_bitrate_title_;

  labels_play_data_ << label_filetype_
                    << label_length_
                    << label_samplerate_
                    << label_bitdepth_
                    << label_bitrate_;

  labels_play_all_ = labels_play_ + labels_play_data_;

  textedit_play_ << textedit_play_lyrics_;

  QObject::connect(widget_album_, &ContextAlbum::FadeStopFinished, this, &ContextView::FadeStopFinished);

  // The timer is scheduled for when the next line starts, so it needs to be precise for the line to be highlighted on time.
  timer_synced_lyrics_->setSingleShot(true);
  timer_synced_lyrics_->setTimerType(Qt::PreciseTimer);
  QObject::connect(timer_synced_lyrics_, &QTimer::timeout, this, &ContextView::UpdateSyncedLyricsPosition);

  timer_scroll_->setSingleShot(true);
  QObject::connect(timer_scroll_, &QTimer::timeout, this, &ContextView::ScrollToSyncedLyricsLine);
  animation_scroll_ = new QPropertyAnimation(scrollarea_->verticalScrollBar(), "value", this);
  animation_scroll_->setDuration(kScrollDurationMs);
  animation_scroll_->setEasingCurve(QEasingCurve::OutCubic);
  // Only emitted when the user scrolls, not when the value is set.
  QObject::connect(scrollarea_->verticalScrollBar(), &QScrollBar::actionTriggered, this, [this]() {
    timer_scroll_->stop();
    animation_scroll_->stop();
    elapsed_manual_scroll_.start();
    // Scroll back to the line after the pause even if it's still the same line, but let the user read while playback is paused.
    if (!player_ || player_->GetState() == EngineBase::State::Playing) ScheduleScrollToSyncedLyricsLine(kManualScrollPauseMs);
  });

}

void ContextView::Init(CollectionView *collectionview, AlbumCoverChoiceController *album_cover_choice_controller, SharedPtr<Player> player, SharedPtr<LyricsProviders> lyrics_providers, SharedPtr<NetworkAccessManager> network, SharedPtr<TaggerClient> tagger_client) {

  collectionview_ = collectionview;
  album_cover_choice_controller_ = album_cover_choice_controller;
  player_ = player;

  widget_album_->Init(album_cover_choice_controller_);
  lyrics_fetcher_ = new LyricsFetcher(lyrics_providers, this);
  lyrics_translation_client_ = new LyricsTranslationClient(network, tagger_client, this);
  if (player_) {
    lyrics_translation_client_->SetFileInUseCallback([player](const QString &filename) { return player->engine()->IsFileInUse(filename); });
  }

  QObject::connect(collectionview_, &CollectionView::TotalSongCountUpdated_, this, &ContextView::UpdateNoSong);
  QObject::connect(collectionview_, &CollectionView::TotalArtistCountUpdated_, this, &ContextView::UpdateNoSong);
  QObject::connect(collectionview_, &CollectionView::TotalAlbumCountUpdated_, this, &ContextView::UpdateNoSong);
  QObject::connect(lyrics_fetcher_, &LyricsFetcher::LyricsFetched, this, &ContextView::UpdateLyrics);
  QObject::connect(lyrics_translation_client_, &LyricsTranslationClient::TranslationFinished, this, &ContextView::TranslationFinished);

  AddActions();

}

void ContextView::showEvent(QShowEvent *e) {

  QWidget::showEvent(e);

  // The active line was not updated while hidden.
  if (!synced_lyrics_lines_.isEmpty()) {
    UpdateSyncedLyricsPosition();
    // Scrolling was stopped when the view was hidden, and the active line can still be the same.
    if (!player_ || player_->GetState() == EngineBase::State::Playing) ScheduleScrollToSyncedLyricsLine();
  }

  // The lyrics are not translated while hidden.
  TranslateLyrics();

}

void ContextView::hideEvent(QHideEvent *e) {

  timer_synced_lyrics_->stop();
  StopScrolling();

  QWidget::hideEvent(e);

}

void ContextView::dragEnterEvent(QDragEnterEvent *e) {

  if (song_playing_.is_valid() && AlbumCoverChoiceController::CanAcceptDrag(e)) {
    e->acceptProposedAction();
  }

  QWidget::dragEnterEvent(e);

}

void ContextView::dropEvent(QDropEvent *e) {

  if (song_playing_.is_valid()) {
    album_cover_choice_controller_->SaveCover(song_playing_, e);
  }

  QWidget::dropEvent(e);

}

void ContextView::ActionEditLyrics() {

  if (song_playing_.is_valid()) {
    Q_EMIT EditLyrics(song_playing_);
  }

}

// The song playing has the file type from the engine, which can be a type without tags, like ALAC for an MP4 file, so the original metadata of its playlist item is used when it's still the current item, like when the lyrics are edited.
bool ContextView::IsPlayingSongEditable() const {

  if (!song_playing_.is_valid()) return false;

  const PlaylistItemPtr item = player_ ? player_->GetCurrentItem() : PlaylistItemPtr();
  if (item && item->OriginalMetadata().url() == song_playing_.url() && item->OriginalMetadata().beginning_nanosec() == song_playing_.beginning_nanosec()) {
    return item->OriginalMetadata().IsEditable();
  }

  return song_playing_.IsEditable();

}

void ContextView::contextMenuEvent(QContextMenuEvent *e) {

  if (menu_options_ && widget_stacked_->currentWidget() == widget_stop_) {
    menu_options_->popup(mapToGlobal(e->pos()));
  }
  // The lyrics of the playing song can be edited when the song can be edited.
  else if (menu_playing_ && IsPlayingSongEditable()) {
    menu_playing_->popup(mapToGlobal(e->pos()));
  }
  else {
    QWidget::contextMenuEvent(e);
  }

}

void ContextView::LyricsContextMenu(const QPoint pos) {

  QMenu *menu = textedit_play_lyrics_->createStandardContextMenu(pos);
  menu->setAttribute(Qt::WA_DeleteOnClose);

  // The position is in the coordinates of the viewport, like the mouse events.
  const std::optional<qsizetype> line = SyncedLyricsLineAt(pos);
  if (line && SyncedLyricsSeekPosition(*line)) {
    action_seek_to_line_ = new QAction(IconLoader::Load(u"media-playback-start"_s), tr("Seek to line"), menu);
    QObject::connect(action_seek_to_line_, &QAction::triggered, this, [this, line]() { SeekToSyncedLyricsLine(*line); });
    QAction *first_action = menu->actions().value(0);
    menu->insertAction(first_action, action_seek_to_line_);
    menu->insertSeparator(first_action);
  }

  if (!synced_lyrics_lines_.isEmpty()) {
    menu->addSeparator();
    QAction *action_scroll_to_line = menu->addAction(tr("Scroll to current line"));
    QObject::connect(action_scroll_to_line, &QAction::triggered, this, [this]() {
      elapsed_manual_scroll_.invalidate();
      ScrollToSyncedLyricsLine();
    });
  }

  if (action_edit_lyrics_ && IsPlayingSongEditable()) {
    menu->addSeparator();
    menu->addAction(action_edit_lyrics_);
  }
  menu->popup(textedit_play_lyrics_->viewport()->mapToGlobal(pos));

}

void ContextView::AddActions() {

  action_show_album_ = new QAction(tr("Show album cover"), this);
  action_show_album_->setCheckable(true);
  action_show_album_->setChecked(true);

  action_show_data_ = new QAction(tr("Show song technical data"), this);
  action_show_data_->setCheckable(true);
  action_show_data_->setChecked(true);

  action_show_lyrics_ = new QAction(tr("Show song lyrics"), this);
  action_show_lyrics_->setCheckable(true);
  action_show_lyrics_->setChecked(true);

  action_search_lyrics_ = new QAction(tr("Automatically search for song lyrics"), this);
  action_search_lyrics_->setCheckable(true);
  action_search_lyrics_->setChecked(true);

  menu_options_->addAction(action_show_album_);
  menu_options_->addAction(action_show_data_);
  menu_options_->addAction(action_show_lyrics_);
  menu_options_->addAction(action_search_lyrics_);
  menu_options_->addSeparator();

  action_edit_lyrics_ = new QAction(IconLoader::Load(u"view-media-lyrics"_s), tr("Edit lyrics..."), this);
  menu_playing_->addAction(action_edit_lyrics_);
  QObject::connect(action_edit_lyrics_, &QAction::triggered, this, &ContextView::ActionEditLyrics);

  ReloadSettings();

  QObject::connect(action_show_album_, &QAction::triggered, this, &ContextView::ActionShowAlbum);
  QObject::connect(action_show_data_, &QAction::triggered, this, &ContextView::ActionShowData);
  QObject::connect(action_show_lyrics_, &QAction::triggered, this, &ContextView::ActionShowLyrics);
  QObject::connect(action_search_lyrics_, &QAction::triggered, this, &ContextView::ActionSearchLyrics);

}

void ContextView::ReloadSettings() {

  QString default_font;
  if (QFontDatabase::families().contains(QLatin1String(ContextSettings::kDefaultFontFamily))) {
    default_font = QLatin1String(ContextSettings::kDefaultFontFamily);
  }
  else {
    default_font = font().family();
  }

  Settings s;
  s.beginGroup(ContextSettings::kSettingsGroup);
  title_fmt_ = s.value(ContextSettings::kSettingsTitleFmt, QLatin1String(ContextSettings::kDefaultTitleFmt)).toString();
  summary_fmt_ = s.value(ContextSettings::kSettingsSummaryFmt, QLatin1String(ContextSettings::kDefaultSummaryFmt)).toString();
  action_show_album_->setChecked(s.value(ContextSettings::kAlbum, ContextSettings::kDefaultAlbum).toBool());
  action_show_data_->setChecked(s.value(ContextSettings::kTechnicalData, ContextSettings::kDefaultTechnicalData).toBool());
  action_show_lyrics_->setChecked(s.value(ContextSettings::kSongLyrics, ContextSettings::kDefaultSongLyrics).toBool());
  action_search_lyrics_->setChecked(s.value(ContextSettings::kSearchLyrics, ContextSettings::kDefaultSearchLyrics).toBool());
  synced_lyrics_enabled_ = s.value(ContextSettings::kSyncedLyrics, ContextSettings::kDefaultSyncedLyrics).toBool();
  synced_lyrics_click_to_seek_ = s.value(ContextSettings::kSyncedLyricsClickToSeek, ContextSettings::kDefaultSyncedLyricsClickToSeek).toBool();
  // Font sizes which are not positive, for example from an edited configuration file, fall back to the defaults.
  qreal font_size_headline = s.value(ContextSettings::kFontSizeHeadline, ContextSettings::kDefaultFontSizeHeadline).toReal();
  if (font_size_headline <= 0) font_size_headline = ContextSettings::kDefaultFontSizeHeadline;
  qreal font_size_normal = s.value(ContextSettings::kFontSizeNormal, font().pointSizeF()).toReal();
  if (font_size_normal <= 0) font_size_normal = font().pointSizeF();
  font_headline_.setFamily(s.value(ContextSettings::kFontHeadline, default_font).toString());
  font_headline_.setPointSizeF(font_size_headline);
  font_nosong_.setFamily(font_headline_.family());
  font_nosong_.setPointSizeF(font_headline_.pointSizeF() * 1.6F);
  // Start from the widget font, so it is used as it is when there is no valid point size, a size from earlier settings is not kept.
  font_normal_ = font();
  font_normal_.setFamily(s.value(ContextSettings::kFontNormal, default_font).toString());
  // The default font can have a pixel size instead of a point size, then the point size is not positive either.
  if (font_size_normal > 0) font_normal_.setPointSizeF(font_size_normal);
  const bool synced_lyrics_scroll = synced_lyrics_scroll_;
  synced_lyrics_scroll_ = s.value(ContextSettings::kSyncedLyricsScroll, ContextSettings::kDefaultSyncedLyricsScroll).toBool();
  LoadLyricsFormats(s);
  s.endGroup();

  // The lyrics text is set again when the translation in it is no longer right, because the service, the language or the style of the translation can be different.
  if (translation_shown_) synced_lyrics_shown_.clear();
  // A failed translation is tried again.
  if (lyrics_translation_client_->ReloadSettings() || !translation_error_.isEmpty()) ClearTranslation();

  UpdateFonts();
  // Refresh the current line even when playback is paused or its timestamp has not changed.
  SetSyncedLyricsLineFormat(synced_lyrics_line_, true);
  // Scrolling can still be waiting for the pause after scrolling manually when it's turned off.
  if (!synced_lyrics_scroll_ && synced_lyrics_scroll) StopScrolling();
  // The active line can still be the same when scrolling was turned on.
  if (synced_lyrics_scroll_ && !synced_lyrics_scroll && (!player_ || player_->GetState() == EngineBase::State::Playing)) ScheduleScrollToSyncedLyricsLine();

  if (widget_stacked_->currentWidget() == widget_stop_) {
    NoSong();
  }
  else {
    SetSong();
    // The changed settings can leave the song without lyrics to show, for example when synchronized lyrics are disabled.
    SearchLyrics();
  }

}

void ContextView::Playing() {

  // Reschedule right away when playback resumes, the timer is stopped while paused.
  // Deferred, the player emits Playing() before its state is updated, so it would still be paused here.
  if (!synced_lyrics_lines_.isEmpty()) {
    timer_synced_lyrics_->start(0);
  }

}

void ContextView::Paused() {

  // The position does not change while paused, so the active line is only updated once, for example when a song starts paused, Playing() reschedules when playback resumes.
  // Deferred like in Playing().
  if (!synced_lyrics_lines_.isEmpty()) {
    timer_synced_lyrics_->start(0);
  }

}

void ContextView::Stopped() {

  CancelLyricsClick();
  DisableSeekToLine();

  song_playing_ = Song();
  widget_album_->set_song_playing(song_playing_);
  song_prev_ = Song();
  lyrics_.clear();
  synced_lyrics_.clear();
  fetched_lyrics_.clear();
  fetched_synced_lyrics_.clear();
  fetched_lyrics_provider_.clear();
  synced_lyrics_shown_.clear();
  synced_lyrics_lines_.clear();
  synced_lyrics_line_ = -1;
  timer_synced_lyrics_->stop();
  StopScrolling();
  lyrics_lines_.clear();
  ClearTranslation();
  lyrics_translation_client_->SetPlayingFile(QString());
  // Ignore a pending lyrics search, so a late result does not show lyrics or restart the timer with no song playing.
  lyrics_id_ = -1;
  image_original_ = QImage();
  widget_album_->SetImage();

}

void ContextView::Seeked(const qint64 microseconds) {

  // Update the active line right away from the seek position, seeking is asynchronous, so the engine can still report the position before seeking.
  if (!synced_lyrics_lines_.isEmpty()) {
    UpdateSyncedLyricsLine(microseconds / 1000 + synced_lyrics_offset_msec_);
  }

}

void ContextView::SongChanged(const Song &song) {

  // Changed lyrics, for example from editing the tags of the playing song, need a full update to be shown.
  if (widget_stacked_->currentWidget() == widget_play_ && song_playing_.is_valid() && song == song_playing_ && song.title() == song_playing_.title() && song.album() == song_playing_.album() && song.artist() == song_playing_.artist() && !HaveLyricsChanged(song)) {
    UpdateSong(song);
  }
  else {
    CancelLyricsClick();
    DisableSeekToLine();
    // Show the lyrics of another song again even if they are the same, so they are also translated for this song.
    if (song.url() != song_playing_.url()) synced_lyrics_shown_.clear();
    song_prev_ = song_playing_;
    song_playing_ = song;
    widget_album_->set_song_playing(song_playing_);
    lyrics_ = song.lyrics();
    synced_lyrics_ = song.synced_lyrics();
    fetched_lyrics_.clear();
    fetched_synced_lyrics_.clear();
    fetched_lyrics_provider_.clear();
    lyrics_id_ = -1;
    lyrics_tried_ = false;
    elapsed_manual_scroll_.invalidate();
    lyrics_translation_client_->SetPlayingFile(song_playing_.url().toLocalFile());
    SetSong();
  }

  SearchLyrics();

}

// The fetched lyrics are already shown when they are saved to the song, the lyrics and the synchronized lyrics are saved one at a time.
// They are not changed then, otherwise the view would switch between them until both are saved, and the selection would be lost.
bool ContextView::HaveLyricsChanged(const Song &song) const {

  const bool have_fetched_lyrics = !fetched_lyrics_provider_.isEmpty();
  const bool lyrics_saved = have_fetched_lyrics && song_playing_.lyrics().isEmpty() && song.lyrics() == fetched_lyrics_;
  const bool synced_lyrics_saved = have_fetched_lyrics && song_playing_.synced_lyrics().isEmpty() && song.synced_lyrics() == fetched_synced_lyrics_;

  return (song.lyrics() != song_playing_.lyrics() && !lyrics_saved) || (song.synced_lyrics() != song_playing_.synced_lyrics() && !synced_lyrics_saved);

}

void ContextView::SearchLyrics() {

  // Synchronized lyrics from the tags are only enough when they are valid LRC and shown, otherwise search for plain lyrics.
  // synced_lyrics_lines_ is only set by SetLyricsText() under those conditions.
  const bool have_lyrics = !lyrics_.isEmpty() || !synced_lyrics_lines_.isEmpty();
  if (!have_lyrics && action_show_lyrics_->isChecked() && action_search_lyrics_->isChecked() && !song_playing_.artist().isEmpty() && !song_playing_.title().isEmpty() && !lyrics_tried_ && lyrics_id_ == -1) {
    lyrics_fetcher_->Clear();
    lyrics_tried_ = true;
    lyrics_id_ = static_cast<qint64>(lyrics_fetcher_->Search(song_playing_.effective_albumartist(), song_playing_.artist(), song_playing_.album(), song_playing_.title(), song_playing_.length_nanosec() / kNsecPerSec));
  }

}

void ContextView::FadeStopFinished() {

  // A song can start while fading to the stopped cover, before its own cover is loaded, the song is still shown then.
  if (song_playing_.is_valid()) return;

  widget_stacked_->setCurrentWidget(widget_stop_);
  NoSong();
  ResetSong();
  widget_stacked_->updateGeometry();

}

QString ContextView::LyricsProviderText(const QString &provider) {
  return tr("(Lyrics from %1)").arg(provider);
}

QString ContextView::DataLabelText(const int value, const QString &suffix) {
  return value <= 0 ? QString() : (QString::number(value) + QLatin1Char(' ') + suffix);
}

void ContextView::SetDataLabel(QLabel *title_label, QLabel *label, const QString &text) {

  // The title and value are hidden together when there is no value.
  if (text.isEmpty()) {
    title_label->hide();
    label->hide();
    label->clear();
  }
  else {
    title_label->show();
    label->show();
    label->setText(text);
  }

}

void ContextView::UpdateNoSong() {
  if (widget_stacked_->currentWidget() == widget_stop_) NoSong();
}

void ContextView::NoSong() {

  if (!widget_album_->isVisibleTo(this)) {
    widget_album_->show();
  }

  textedit_top_->setFont(font_nosong_);
  textedit_top_->SetText(tr("No song playing"));

  QString html;
  html += CountText(kSongCount, collectionview_->TotalSongs(), u"%1 song"_s, u"%1 songs"_s);
  html += "<br />"_L1;
  html += CountText(kArtistCount, collectionview_->TotalArtists(), u"%1 artist"_s, u"%1 artists"_s);
  html += "<br />"_L1;
  html += CountText(kAlbumCount, collectionview_->TotalAlbums(), u"%1 album"_s, u"%1 albums"_s);
  html += "<br />"_L1;

  label_stop_summary_->setFont(font_normal_);
  label_stop_summary_->setText(html);

}

void ContextView::UpdateFonts() {

  for (QLabel *l : std::as_const(labels_play_all_)) {
    l->setFont(font_normal_);
  }
  for (QTextEdit *e : std::as_const(textedit_play_)) {
    e->setFont(font_normal_);
  }

}

void ContextView::SetSong() {

  textedit_top_->setFont(font_headline_);
  textedit_top_->SetText(QStringLiteral("<b>%1</b><br />%2").arg(song_playing_.ReplaceMessage(title_fmt_, u"<br />"_s, Song::HtmlEscape::Yes), song_playing_.ReplaceMessage(summary_fmt_, u"<br />"_s, Song::HtmlEscape::Yes)));

  label_stop_summary_->clear();

  bool widget_album_changed = !song_prev_.is_valid();
  if (action_show_album_->isChecked() && !widget_album_->isVisibleTo(this)) {
    widget_album_->show();
    widget_album_changed = true;
  }
  else if (!action_show_album_->isChecked() && widget_album_->isVisibleTo(this)) {
    widget_album_->hide();
    widget_album_changed = true;
  }
  if (widget_album_changed) Q_EMIT AlbumEnabledChanged();

  if (action_show_data_->isChecked()) {
    widget_play_data_->show();
    SetDataLabel(label_filetype_title_, label_filetype_, song_playing_.TextForFiletype());
    SetDataLabel(label_length_title_, label_length_, song_playing_.length_nanosec() <= 0 ? QString() : Utilities::PrettyTimeNanosec(song_playing_.length_nanosec()));
    SetDataLabel(label_samplerate_title_, label_samplerate_, DataLabelText(song_playing_.samplerate(), tr("Hz")));
    SetDataLabel(label_bitdepth_title_, label_bitdepth_, DataLabelText(song_playing_.bitdepth(), tr("Bit")));
    SetDataLabel(label_bitrate_title_, label_bitrate_, DataLabelText(song_playing_.bitrate(), tr("kbps")));
    spacer_play_data_->changeSize(20, 20, QSizePolicy::Fixed);
  }
  else {
    widget_play_data_->hide();
    label_filetype_->clear();
    label_length_->clear();
    label_samplerate_->clear();
    label_bitdepth_->clear();
    label_bitrate_->clear();
    spacer_play_data_->changeSize(0, 0, QSizePolicy::Fixed);
  }

  SetLyricsText();

  widget_stacked_->setCurrentWidget(widget_play_);
  widget_stacked_->updateGeometry();

}

void ContextView::UpdateSong(const Song &song) {

  const QString top_text = QStringLiteral("<b>%1</b><br />%2").arg(song.ReplaceMessage(title_fmt_, u"<br />"_s, Song::HtmlEscape::Yes), song.ReplaceMessage(summary_fmt_, u"<br />"_s, Song::HtmlEscape::Yes));
  if (top_text != textedit_top_->Text()) {
    textedit_top_->SetText(top_text);
  }

  if (action_show_data_->isChecked()) {
    if (song.filetype() != song_playing_.filetype()) {
      SetDataLabel(label_filetype_title_, label_filetype_, song.TextForFiletype());
    }
    if (song.length_nanosec() != song_playing_.length_nanosec()) {
      SetDataLabel(label_length_title_, label_length_, song.length_nanosec() <= 0 ? QString() : Utilities::PrettyTimeNanosec(song.length_nanosec()));
    }
    if (song.samplerate() != song_playing_.samplerate()) {
      SetDataLabel(label_samplerate_title_, label_samplerate_, DataLabelText(song.samplerate(), tr("Hz")));
    }
    if (song.bitdepth() != song_playing_.bitdepth()) {
      SetDataLabel(label_bitdepth_title_, label_bitdepth_, DataLabelText(song.bitdepth(), tr("Bit")));
    }
    if (song.bitrate() != song_playing_.bitrate()) {
      SetDataLabel(label_bitrate_title_, label_bitrate_, DataLabelText(song.bitrate(), tr("kbps")));
    }
  }

  song_playing_ = song;
  widget_album_->set_song_playing(song_playing_);

  widget_stacked_->updateGeometry();

}

void ContextView::ResetSong() {

  for (QLabel *l : std::as_const(labels_play_data_)) {
    l->clear();
  }

  for (QTextEdit *l : std::as_const(textedit_play_)) {
    l->clear();
  }

  widget_play_data_->hide();
  textedit_play_lyrics_->hide();
  timer_synced_lyrics_->stop();

}

void ContextView::UpdateLyrics(const quint64 id, const LyricsSearchResult &result) {

  if (static_cast<qint64>(id) != lyrics_id_) return;

  // Fetched lyrics are kept apart from the lyrics from the tags, so the tags are still used if the settings change.
  if (result.lyrics.isEmpty() && result.synced_lyrics.isEmpty()) {
    fetched_lyrics_ = tr("No lyrics found.") + u'\n';
    fetched_synced_lyrics_.clear();
    fetched_lyrics_provider_.clear();
  }
  else {
    fetched_lyrics_ = result.lyrics;
    fetched_synced_lyrics_ = result.synced_lyrics;
    fetched_lyrics_provider_ = result.provider;
    // Save the lyrics the song does not have yet, to the tags or the database depending on the collection settings.
    if (song_playing_.is_local_collection_song()) {
      Q_EMIT SaveLyrics(song_playing_, song_playing_.lyrics().isEmpty() ? result.lyrics : QString(), song_playing_.synced_lyrics().isEmpty() ? result.synced_lyrics : QString());
    }
  }
  lyrics_id_ = -1;

  SetLyricsText();

}

void ContextView::SetLyricsText() {

  if (!action_show_lyrics_->isChecked()) {
    DisableSeekToLine();
    synced_lyrics_lines_.clear();
    synced_lyrics_line_ = -1;
    synced_lyrics_shown_.clear();
    timer_synced_lyrics_->stop();
    StopScrolling();
    textedit_play_lyrics_->Clear();
    textedit_play_lyrics_->hide();
    SetLyricsLines(QStringList());
    return;
  }

  // Prefer synchronized lyrics from the tags over fetched ones, and fall back to plain lyrics if they are disabled or not valid LRC.
  const Utilities::LRCLines *lrc_lines = nullptr;
  QString synced_lyrics;
  QString synced_lyrics_provider;
  if (synced_lyrics_enabled_) {
    const std::optional<Utilities::LRCLines> &tag_lrc_lines = ParseSyncedLyrics(parsed_tag_synced_lyrics_, synced_lyrics_);
    if (tag_lrc_lines.has_value() && !tag_lrc_lines->isEmpty()) {
      lrc_lines = &*tag_lrc_lines;
      synced_lyrics = synced_lyrics_;
      // Lyrics from the tags of a CUE track are for the whole media file, while the position is relative to the start of the track.
      // Lyrics in the database are for the track itself, like the fetched lyrics which were saved there.
      synced_lyrics_offset_msec_ = song_playing_.synced_lyrics_storage_type() == Song::StorageType::Database ? 0 : song_playing_.beginning_nanosec() / kNsecPerMsec;
    }
    else {
      const std::optional<Utilities::LRCLines> &fetched_lrc_lines = ParseSyncedLyrics(parsed_fetched_synced_lyrics_, fetched_synced_lyrics_);
      if (fetched_lrc_lines.has_value() && !fetched_lrc_lines->isEmpty()) {
        lrc_lines = &*fetched_lrc_lines;
        synced_lyrics = fetched_synced_lyrics_;
        synced_lyrics_provider = fetched_lyrics_provider_;
        // Fetched lyrics are for the track itself.
        synced_lyrics_offset_msec_ = 0;
      }
    }
  }

  if (lrc_lines) {
    // Only replace the text if the lyrics changed, so a selection in the lyrics is kept.
    const QString synced_lyrics_shown = synced_lyrics + u'\n' + synced_lyrics_provider;
    if (synced_lyrics_shown != synced_lyrics_shown_ || textedit_play_lyrics_->isHidden()) {
      synced_lyrics_shown_ = synced_lyrics_shown;
      synced_lyrics_lines_ = *lrc_lines;
      StopScrolling();
      synced_lyrics_line_ = -1;
      SetSyncedLyricsText(synced_lyrics_provider);
      textedit_play_lyrics_->show();
      ScheduleScrollToSyncedLyricsLine();
    }
    // Deferred, when the song changes, the engine still has the previous song here, so the active line would be for the position in that song.
    timer_synced_lyrics_->start(0);
    // The text can be unchanged when the translation was turned on.
    TranslateLyrics();
    return;
  }

  DisableSeekToLine();
  synced_lyrics_lines_.clear();
  synced_lyrics_line_ = -1;
  synced_lyrics_shown_.clear();
  timer_synced_lyrics_->stop();
  StopScrolling();

  QString text;
  QString provider_text;
  bool translate = true;
  if (!lyrics_.isEmpty()) {
    text = lyrics_;
  }
  else if (!fetched_lyrics_.isEmpty()) {
    text = fetched_lyrics_;
    if (!fetched_lyrics_provider_.isEmpty()) {
      provider_text = "\n\n"_L1 + LyricsProviderText(fetched_lyrics_provider_) + u'\n';
    }
    else {
      // The text that no lyrics were found.
      translate = false;
    }
  }

  if (text.isEmpty()) {
    textedit_play_lyrics_->Clear();
    textedit_play_lyrics_->hide();
    SetLyricsLines(QStringList());
  }
  else {
    // Lyrics are plain text, rich text detection would render lyrics starting with something like a tag as HTML.
    textedit_play_lyrics_->SetPlainText(text);
    QStringList lines;
    if (translate) {
      for (QTextBlock block = textedit_play_lyrics_->document()->begin(); block.isValid(); block = block.next()) {
        lines << block.text().replace(QChar(QChar::LineSeparator), u' ');
      }
    }
    if (!provider_text.isEmpty()) {
      QTextCursor cursor(textedit_play_lyrics_->document());
      cursor.movePosition(QTextCursor::End);
      cursor.insertText(provider_text);
      textedit_play_lyrics_->updateGeometry();
    }
    textedit_play_lyrics_->show();
    SetLyricsLines(lines);
  }

}

const std::optional<Utilities::LRCLines> &ContextView::ParseSyncedLyrics(ParsedSyncedLyrics &parsed_synced_lyrics, const QString &synced_lyrics) {

  if (synced_lyrics != parsed_synced_lyrics.synced_lyrics) {
    parsed_synced_lyrics.synced_lyrics = synced_lyrics;
    parsed_synced_lyrics.lrc_lines = Utilities::ParseLRC(synced_lyrics);
  }

  return parsed_synced_lyrics.lrc_lines;

}

void ContextView::SetSyncedLyricsText(const QString &provider) {

  CancelLyricsClick();
  DisableSeekToLine();

  // One block per line, so the block number is the line number when marking the active line.
  // Characters which insertText() turns into a new block are replaced, otherwise the block numbers would no longer match the lines.
  // The line separator is replaced too, it separates the line from the translation in the same block.
  textedit_play_lyrics_->Clear();
  QTextCursor cursor(textedit_play_lyrics_->document());
  const QTextCharFormat char_format;
  QStringList lines;
  lines.reserve(synced_lyrics_lines_.size());
  for (qsizetype i = 0; i < synced_lyrics_lines_.size(); ++i) {
    if (i > 0) cursor.insertBlock();
    QString text = synced_lyrics_lines_.at(i).text;
    for (const QChar c : {QChar(u'\r'), QChar(u'\n'), QChar(QChar::ParagraphSeparator), QChar(QChar::LineSeparator), QChar(0xFDD0), QChar(0xFDD1)}) {
      text.replace(c, u' ');
    }
    cursor.insertText(text, char_format);
    lines << text;
  }

  if (!provider.isEmpty()) {
    cursor.insertBlock();
    cursor.insertBlock();
    cursor.insertText(LyricsProviderText(provider), char_format);
  }

  textedit_play_lyrics_->updateGeometry();
  UpdateLyricsCursor(textedit_play_lyrics_->viewport()->mapFromGlobal(QCursor::pos()));

  SetLyricsLines(lines);

}

void ContextView::LoadLyricsFormats(const Settings &s) {

  synced_lyrics_format_ = LyricsStyleFormat(s, {ContextSettings::kSyncedLyricsCustomFont, ContextSettings::kSyncedLyricsFont, ContextSettings::kSyncedLyricsFontSize, ContextSettings::kSyncedLyricsBold, ContextSettings::kSyncedLyricsItalic, ContextSettings::kSyncedLyricsUnderline, ContextSettings::kSyncedLyricsSystemColor, ContextSettings::kSyncedLyricsColor, ContextSettings::kSyncedLyricsAlbumCoverColor, ContextSettings::kDefaultSyncedLyricsBold, ContextSettings::kDefaultSyncedLyricsItalic}, font_normal_);
  translated_lyrics_format_ = LyricsStyleFormat(s, {ContextSettings::kTranslatedLyricsCustomFont, ContextSettings::kTranslatedLyricsFont, ContextSettings::kTranslatedLyricsFontSize, ContextSettings::kTranslatedLyricsBold, ContextSettings::kTranslatedLyricsItalic, ContextSettings::kTranslatedLyricsUnderline, ContextSettings::kTranslatedLyricsSystemColor, ContextSettings::kTranslatedLyricsColor, ContextSettings::kTranslatedLyricsAlbumCoverColor, ContextSettings::kDefaultTranslatedLyricsBold, ContextSettings::kDefaultTranslatedLyricsItalic}, font_normal_);
  current_translated_lyrics_format_ = translated_lyrics_format_;
  if (s.value(ContextSettings::kCurrentTranslatedLyricsCustomStyle, ContextSettings::kDefaultCurrentTranslatedLyricsCustomStyle).toBool()) {
    current_translated_lyrics_format_ = LyricsStyleFormat(s, {ContextSettings::kCurrentTranslatedLyricsCustomFont, ContextSettings::kCurrentTranslatedLyricsFont, ContextSettings::kCurrentTranslatedLyricsFontSize, ContextSettings::kCurrentTranslatedLyricsBold, ContextSettings::kCurrentTranslatedLyricsItalic, ContextSettings::kCurrentTranslatedLyricsUnderline, ContextSettings::kCurrentTranslatedLyricsSystemColor, ContextSettings::kCurrentTranslatedLyricsColor, ContextSettings::kCurrentTranslatedLyricsAlbumCoverColor, ContextSettings::kDefaultCurrentTranslatedLyricsBold, ContextSettings::kDefaultTranslatedLyricsItalic}, font_normal_);
  }

}

void ContextView::UpdateLyricsFormats() {

  // There are no lyrics before Init().
  if (!lyrics_translation_client_) return;

  Settings s;
  s.beginGroup(ContextSettings::kSettingsGroup);
  LoadLyricsFormats(s);
  s.endGroup();

  // The translations are only in the same block as the lyrics when they don't replace the lyrics.
  if (translation_shown_) {
    QTextCursor cursor(textedit_play_lyrics_->document());
    cursor.beginEditBlock();
    for (QTextBlock text_block = textedit_play_lyrics_->document()->begin(); text_block.isValid(); text_block = text_block.next()) {
      const qsizetype separator = text_block.text().indexOf(QChar(QChar::LineSeparator));
      if (separator == -1) continue;
      cursor.setPosition(text_block.position() + static_cast<int>(separator) + 1);
      cursor.setPosition(text_block.position() + text_block.length() - 1, QTextCursor::KeepAnchor);
      cursor.setCharFormat(translated_lyrics_format_);
    }
    cursor.endEditBlock();
  }
  SetSyncedLyricsLineFormat(synced_lyrics_line_, true);

}

void ContextView::SetAlbumCoverColor(const QColor &color) {

  if (color == album_cover_color_) return;

  album_cover_color_ = color;
  UpdateLyricsFormats();

}

void ContextView::changeEvent(QEvent *e) {

  // The color of the album cover needs to be readable on the new background.
  if (e->type() == QEvent::PaletteChange && album_cover_color_.isValid()) UpdateLyricsFormats();

  QWidget::changeEvent(e);

}

QTextCharFormat ContextView::LyricsStyleFormat(const Settings &s, const LyricsStyleSettings &style, const QFont &default_font) const {

  QTextCharFormat char_format;
  // Without a custom font, the format has no font, so the text has the font of the lyrics.
  if (s.value(style.custom_font, false).toBool()) {
    char_format.setFontFamilies(QStringList() << s.value(style.font, default_font.family()).toString());
    const qreal font_size = s.value(style.font_size, default_font.pointSizeF()).toReal();
    if (font_size > 0) char_format.setFontPointSize(font_size);
  }
  char_format.setFontWeight(s.value(style.bold, style.default_bold).toBool() ? QFont::Bold : QFont::Normal);
  char_format.setFontItalic(s.value(style.italic, style.default_italic).toBool());
  char_format.setFontUnderline(s.value(style.underline, false).toBool());
  if (album_cover_color_.isValid() && s.value(style.album_cover_color, false).toBool()) {
    char_format.setForeground(Utilities::ColorWithContrast(album_cover_color_, textedit_play_lyrics_->palette().color(textedit_play_lyrics_->viewport()->backgroundRole()), 4.5F));
  }
  else if (!s.value(style.system_color, true).toBool()) {
    const QColor color = s.value(style.color).value<QColor>();
    if (color.isValid()) char_format.setForeground(color);
  }

  return char_format;

}

void ContextView::SetLyricsLines(const QStringList &lines) {

  // The text was replaced.
  lyrics_lines_ = lines;
  translation_shown_ = false;

  TranslateLyrics();

}

void ContextView::ClearTranslation() {

  lyrics_translation_client_->Cancel();
  translation_source_ = LyricsTranslationStorage::Lyrics();
  translated_lines_.clear();
  translation_error_.clear();
  translation_id_.reset();

}

LyricsTranslationStorage::Lyrics ContextView::LyricsToTranslate() const {

  LyricsTranslationStorage::Lyrics lyrics;
  lyrics.lines = lyrics_lines_;
  // Only set for synchronized lyrics.
  lyrics.times.reserve(synced_lyrics_lines_.size());
  for (const Utilities::LRCLine &lrc_line : synced_lyrics_lines_) lyrics.times << lrc_line.time;
  // CUE tracks share one media file, so the translation can't be saved to it.
  if (song_playing_.url().isLocalFile() && !song_playing_.has_cue()) lyrics.filename = song_playing_.url().toLocalFile();

  return lyrics;

}

void ContextView::TranslateLyrics() {

  if (!lyrics_translation_client_) return;

  // The next song can have the same lines, but its translation is saved separately.
  const LyricsTranslationStorage::Lyrics lyrics = LyricsToTranslate();
  if (lyrics != translation_source_) ClearTranslation();

  if (lyrics_lines_.isEmpty() || !lyrics_translation_client_->config().enabled || translation_shown_ || translation_id_) return;

  if (!translation_source_.lines.isEmpty()) {
    ShowTranslation();
    return;
  }

  // Only translate the lyrics when they are seen, translating is limited by the services. showEvent() translates them when the view is shown.
  if (!isVisible()) return;

  translation_source_ = lyrics;
  translation_id_ = lyrics_translation_client_->Translate(lyrics);

}

void ContextView::TranslationFinished(const quint64 id, const QStringList &translated_lines, const QString &error) {

  if (!translation_id_ || *translation_id_ != id) return;

  translation_id_.reset();
  translated_lines_ = translated_lines;
  translation_error_ = error;

  ShowTranslation();

}

void ContextView::ShowTranslation() {

  // The text moves, so the line under the mouse can be another one.
  CancelLyricsClick();

  translation_shown_ = true;

  // The translation is added to the block of the line, or replaces the text in it, so the block number is still the line number.
  const bool replace = lyrics_translation_client_->config().replace;
  QTextCursor cursor(textedit_play_lyrics_->document());
  cursor.beginEditBlock();
  for (qsizetype i = 0; i < std::min(translated_lines_.size(), lyrics_lines_.size()); ++i) {
    if (translated_lines_.at(i).isEmpty()) continue;
    const QTextBlock block = textedit_play_lyrics_->document()->findBlockByNumber(static_cast<int>(i));
    if (!block.isValid()) break;
    if (replace) {
      cursor.setPosition(block.position());
      cursor.setPosition(block.position() + block.length() - 1, QTextCursor::KeepAnchor);
      cursor.insertText(translated_lines_.at(i), QTextCharFormat());
      continue;
    }
    cursor.setPosition(block.position() + block.length() - 1);
    cursor.insertText(QString(QChar(QChar::LineSeparator)), QTextCharFormat());
    cursor.insertText(translated_lines_.at(i), translated_lyrics_format_);
  }
  if (!translation_error_.isEmpty()) {
    cursor.movePosition(QTextCursor::End);
    cursor.insertBlock();
    cursor.insertText(tr("(Translation failed: %1)").arg(translation_error_), QTextCharFormat());
  }
  cursor.endEditBlock();

  // The new text of the current line needs the format, and the line was moved.
  SetSyncedLyricsLineFormat(synced_lyrics_line_, true);
  ScheduleScrollToSyncedLyricsLine();

  textedit_play_lyrics_->updateGeometry();
  UpdateLyricsCursor(textedit_play_lyrics_->viewport()->mapFromGlobal(QCursor::pos()));

}

std::optional<qsizetype> ContextView::SyncedLyricsLineAt(const QPoint position) const {

  if (synced_lyrics_lines_.isEmpty() || !textedit_play_lyrics_->viewport()->rect().contains(position)) return std::nullopt;

  const QPointF document_position = QPointF(position) + QPointF(textedit_play_lyrics_->horizontalScrollBar()->value(), textedit_play_lyrics_->verticalScrollBar()->value());
  const int text_position = textedit_play_lyrics_->document()->documentLayout()->hitTest(document_position, Qt::ExactHit);
  if (text_position < 0) return std::nullopt;

  const QTextBlock block = textedit_play_lyrics_->document()->findBlock(text_position);
  if (!block.isValid()) return std::nullopt;

  const qsizetype line = block.blockNumber();
  // Exclude the provider attribution and any blocks outside the synchronized lyrics.
  if (line < 0 || line >= synced_lyrics_lines_.size()) return std::nullopt;

  return line;

}

std::optional<quint64> ContextView::SyncedLyricsSeekPosition(const qsizetype line) const {

  if (!player_ || line < 0 || line >= synced_lyrics_lines_.size()) return std::nullopt;
  if (player_->GetState() != EngineBase::State::Playing && player_->GetState() != EngineBase::State::Paused) return std::nullopt;
  const PlaylistItemPtr item = player_->GetCurrentItem();
  if (!item || (item->options() & PlaylistItem::Option::SeekDisabled)) return std::nullopt;

  const qint64 length_nanosec = player_->engine()->length_nanosec();
  const qint64 position_msec = static_cast<qint64>(synced_lyrics_lines_.at(line).time) - synced_lyrics_offset_msec_;
  // Tagged CUE lyrics can include lines belonging to other tracks in the same media file.
  if (length_nanosec <= 0 || position_msec < 0 || position_msec > length_nanosec / kNsecPerMsec) return std::nullopt;

  return static_cast<quint64>(position_msec * kNsecPerMsec);

}

void ContextView::UpdateLyricsCursor(const QPoint position) {

  lyrics_cursor_shape_ = Qt::IBeamCursor;
  // Without seeking by clicking a line, the synchronized lyrics are like other text.
  if (!synced_lyrics_lines_.isEmpty() && synced_lyrics_click_to_seek_) {
    const std::optional<qsizetype> line = SyncedLyricsLineAt(position);
    lyrics_cursor_shape_ = line && SyncedLyricsSeekPosition(*line) ? Qt::PointingHandCursor : Qt::ArrowCursor;
  }
  if (textedit_play_lyrics_->viewport()->cursor().shape() != lyrics_cursor_shape_) {
    textedit_play_lyrics_->viewport()->setCursor(lyrics_cursor_shape_);
  }

}

void ContextView::SeekToSyncedLyricsLine(const qsizetype line) {

  const std::optional<quint64> position = SyncedLyricsSeekPosition(line);
  if (!position) return;

  // Return keyboard focus to the view so playback keys reach MainWindow instead of QTextEdit.
  setFocus(Qt::MouseFocusReason);
  player_->SeekToNanosec(*position);

}

// Disables seeking to a line from the lyrics menu which is open, the line was for the song or the lyrics which were shown when the menu was opened.
void ContextView::DisableSeekToLine() {

  // The line number is only valid for the lyrics which were shown, the same line number in the lyrics of the next song would seek in that song.
  if (action_seek_to_line_) action_seek_to_line_->setEnabled(false);

}

void ContextView::CancelLyricsClick() {

  lyrics_click_.reset();

}

bool ContextView::eventFilter(QObject *watched, QEvent *event) {

  if (watched != textedit_play_lyrics_->viewport()) return QWidget::eventFilter(watched, event);
  // QTextEdit changes its viewport cursor during mouse handling; retain the lyric hover cursor.
  if (event->type() == QEvent::CursorChange) {
    if (synced_lyrics_lines_.isEmpty() || !synced_lyrics_click_to_seek_) lyrics_cursor_shape_ = Qt::IBeamCursor;
    if (textedit_play_lyrics_->viewport()->cursor().shape() != lyrics_cursor_shape_) {
      textedit_play_lyrics_->viewport()->setCursor(lyrics_cursor_shape_);
    }
    return QWidget::eventFilter(watched, event);
  }
  if (synced_lyrics_lines_.isEmpty() || !synced_lyrics_click_to_seek_) {
    CancelLyricsClick();
    UpdateLyricsCursor(textedit_play_lyrics_->viewport()->mapFromGlobal(QCursor::pos()));
    return QWidget::eventFilter(watched, event);
  }

  switch (event->type()) {
    case QEvent::MouseButtonPress:{
      CancelLyricsClick();
      const QMouseEvent *mouse_event = static_cast<QMouseEvent*>(event);
      if (mouse_event->button() != Qt::LeftButton || mouse_event->modifiers() != Qt::NoModifier) break;

      const QPoint position = mouse_event->position().toPoint();
      const std::optional<qsizetype> line = SyncedLyricsLineAt(position);
      if (line && SyncedLyricsSeekPosition(*line)) lyrics_click_ = LyricsClick{position, *line};
      break;
    }

    case QEvent::MouseMove:{
      const QMouseEvent *mouse_event = static_cast<QMouseEvent*>(event);
      UpdateLyricsCursor(mouse_event->position().toPoint());
      if (!lyrics_click_) break;
      const QPoint distance = mouse_event->position().toPoint() - lyrics_click_->position;
      if (!mouse_event->buttons().testFlag(Qt::LeftButton) || mouse_event->modifiers() != Qt::NoModifier || distance.manhattanLength() >= QApplication::startDragDistance()) {
        CancelLyricsClick();
      }
      break;
    }

    case QEvent::MouseButtonRelease:{
      if (!lyrics_click_) break;
      const LyricsClick press = *lyrics_click_;
      CancelLyricsClick();
      const QMouseEvent *mouse_event = static_cast<QMouseEvent*>(event);
      if (mouse_event->button() != Qt::LeftButton || mouse_event->modifiers() != Qt::NoModifier || textedit_play_lyrics_->textCursor().hasSelection()) break;

      const QPoint position = mouse_event->position().toPoint();
      if ((position - press.position).manhattanLength() >= QApplication::startDragDistance()) break;
      const std::optional<qsizetype> line = SyncedLyricsLineAt(position);
      if (!line || *line != press.line) break;

      SeekToSyncedLyricsLine(*line);
      break;
    }

    case QEvent::Enter:{
      UpdateLyricsCursor(textedit_play_lyrics_->viewport()->mapFromGlobal(QCursor::pos()));
      break;
    }

    case QEvent::Wheel:
    case QEvent::Hide:
    case QEvent::Resize:
    case QEvent::UngrabMouse:{
      CancelLyricsClick();
      break;
    }

    default:
      break;
  }

  return QWidget::eventFilter(watched, event);

}

void ContextView::SetSyncedLyricsLineFormat(const qsizetype line, const bool active) {

  if (line < 0 || line >= synced_lyrics_lines_.size()) return;

  // The active line is the last of the lines with the same timestamp, for example from a multiline SYLT entry, so mark all of them.
  qsizetype first_line = line;
  while (first_line > 0 && synced_lyrics_lines_.at(first_line - 1).time == synced_lyrics_lines_.at(line).time) {
    --first_line;
  }

  const QTextBlock first_text_block = textedit_play_lyrics_->document()->findBlockByNumber(static_cast<int>(first_line));
  const QTextBlock last_text_block = textedit_play_lyrics_->document()->findBlockByNumber(static_cast<int>(line));
  if (!first_text_block.isValid() || !last_text_block.isValid()) return;

  // Use a separate cursor, the formatting is changed without touching the text or the user's selection.
  // Replace the format so inactive lines inherit the font and the palette color again.
  const QTextCharFormat char_format = active ? synced_lyrics_format_ : QTextCharFormat();
  QTextCursor cursor(first_text_block);
  for (QTextBlock text_block = first_text_block; text_block.isValid() && text_block.blockNumber() <= last_text_block.blockNumber(); text_block = text_block.next()) {
    // The translation in the same block has its own format.
    const qsizetype separator = text_block.text().indexOf(QChar(QChar::LineSeparator));
    const int length = separator == -1 ? text_block.length() - 1 : static_cast<int>(separator) + 1;
    cursor.setPosition(text_block.position());
    cursor.setPosition(text_block.position() + length, QTextCursor::KeepAnchor);
    cursor.setCharFormat(char_format);
    if (separator != -1) {
      cursor.setPosition(text_block.position() + length);
      cursor.setPosition(text_block.position() + text_block.length() - 1, QTextCursor::KeepAnchor);
      cursor.setCharFormat(active ? current_translated_lyrics_format_ : translated_lyrics_format_);
    }
  }

  // Font styles can change the line wrapping.
  textedit_play_lyrics_->updateGeometry();

}

// Stops scrolling to a line of lyrics which are no longer shown.
void ContextView::StopScrolling() {

  timer_scroll_->stop();
  animation_scroll_->stop();

}

void ContextView::ScheduleScrollToSyncedLyricsLine() {

  ScheduleScrollToSyncedLyricsLine(kScrollDelayMs);

}

void ContextView::ScheduleScrollToSyncedLyricsLine(const int delay_msec) {

  if (synced_lyrics_scroll_ && !synced_lyrics_lines_.isEmpty() && isVisible()) timer_scroll_->start(delay_msec);

}

void ContextView::ScrollToSyncedLyricsLine() {

  if (synced_lyrics_lines_.isEmpty() || !isVisible()) return;

  // Don't scroll while the user is reading other lines, selecting text or clicking a line, try again later.
  if (elapsed_manual_scroll_.isValid() && elapsed_manual_scroll_.elapsed() < kManualScrollPauseMs) {
    ScheduleScrollToSyncedLyricsLine(static_cast<int>(kManualScrollPauseMs - elapsed_manual_scroll_.elapsed()));
    return;
  }
  if (QApplication::mouseButtons() != Qt::NoButton) {
    ScheduleScrollToSyncedLyricsLine();
    return;
  }

  // Before the first line, the top is shown with the title and the album cover.
  int value = 0;
  const QTextBlock block = textedit_play_lyrics_->document()->findBlockByNumber(static_cast<int>(synced_lyrics_line_));
  if (synced_lyrics_line_ >= 0 && block.isValid()) {
    const QRectF rect = textedit_play_lyrics_->document()->documentLayout()->blockBoundingRect(block);
    const QPoint position = textedit_play_lyrics_->viewport()->mapTo(widget_scrollarea_, QPoint(0, qRound(rect.center().y()) - textedit_play_lyrics_->verticalScrollBar()->value()));
    value = position.y() - scrollarea_->viewport()->height() / 2;
  }

  QScrollBar *scrollbar = scrollarea_->verticalScrollBar();
  value = std::clamp(value, scrollbar->minimum(), scrollbar->maximum());
  animation_scroll_->stop();
  if (value == scrollbar->value()) return;
  animation_scroll_->setStartValue(scrollbar->value());
  animation_scroll_->setEndValue(value);
  animation_scroll_->start();

}

qint64 ContextView::SyncedLyricsPositionMsec() const {

  return (player_ ? player_->PositionNanosec() / kNsecPerMsec : 0) + synced_lyrics_offset_msec_;

}

qsizetype ContextView::SyncedLyricsLine(const qint64 position_msec) const {

  // The active line is the last line which started at or before the current position, none before the first line.
  const Utilities::LRCLines::const_iterator it = std::upper_bound(synced_lyrics_lines_.cbegin(), synced_lyrics_lines_.cend(), position_msec, [](const qint64 position, const Utilities::LRCLine &lrc_line) { return position < static_cast<qint64>(lrc_line.time); });

  return std::distance(synced_lyrics_lines_.cbegin(), it) - 1;

}

void ContextView::UpdateSyncedLyricsPosition() {

  UpdateSyncedLyricsLine(SyncedLyricsPositionMsec());

}

void ContextView::UpdateSyncedLyricsLine(const qint64 position_msec) {

  // While hidden, nothing is updated, showEvent() updates the active line when the view is shown again.
  if (synced_lyrics_lines_.isEmpty() || !isVisible()) return;

  const qsizetype line = SyncedLyricsLine(position_msec);

  // Only change the formatting of the previous and new active line.
  if (line != synced_lyrics_line_) {
    SetSyncedLyricsLineFormat(synced_lyrics_line_, false);
    SetSyncedLyricsLineFormat(line, true);
    synced_lyrics_line_ = line;
    ScheduleScrollToSyncedLyricsLine();
  }

  // Only while playing, the position does not change otherwise, Playing() and Seeked() update the active line when that changes.
  if (!player_ || player_->GetState() != EngineBase::State::Playing) {
    timer_synced_lyrics_->stop();
    return;
  }

  // Wake up exactly when the next line starts instead of polling, but check at least regularly in case a position change is missed.
  qint64 next_update_msec = kSyncedLyricsMaxUpdateTimeMs;
  if (line + 1 < synced_lyrics_lines_.size()) {
    next_update_msec = std::clamp(static_cast<qint64>(synced_lyrics_lines_.at(line + 1).time) - position_msec, 1LL, kSyncedLyricsMaxUpdateTimeMs);
  }
  timer_synced_lyrics_->start(static_cast<int>(next_update_msec));

}

void ContextView::AlbumCoverLoaded(const Song &song, const QImage &image) {

  if (song != song_playing_ || image == image_original_) return;

  widget_album_->SetImage(image);
  image_original_ = image;

}

void ContextView::ActionShowAlbum() {

  Settings s;
  s.beginGroup(ContextSettings::kSettingsGroup);
  s.setValue(ContextSettings::kAlbum, action_show_album_->isChecked());
  s.endGroup();

  if (song_playing_.is_valid()) SetSong();

}

void ContextView::ActionShowData() {

  Settings s;
  s.beginGroup(ContextSettings::kSettingsGroup);
  s.setValue(ContextSettings::kTechnicalData, action_show_data_->isChecked());
  s.endGroup();

  if (song_playing_.is_valid()) SetSong();

}

void ContextView::ActionShowLyrics() {

  Settings s;
  s.beginGroup(ContextSettings::kSettingsGroup);
  s.setValue(ContextSettings::kSongLyrics, action_show_lyrics_->isChecked());
  s.endGroup();

  if (song_playing_.is_valid()) SetSong();

  SearchLyrics();

}

void ContextView::ActionSearchLyrics() {

  Settings s;
  s.beginGroup(ContextSettings::kSettingsGroup);
  s.setValue(ContextSettings::kSearchLyrics, action_search_lyrics_->isChecked());
  s.endGroup();

  if (song_playing_.is_valid()) SetSong();

  SearchLyrics();

}
