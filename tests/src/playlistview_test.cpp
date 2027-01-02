/*
 * Strawberry Music Player
 * Copyright 2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include "gtest_include.h"

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <utility>

#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QClipboard>
#include <QCoreApplication>
#include <QContextMenuEvent>
#include <QDrag>
#include <QEvent>
#include <QHeaderView>
#include <QInputDevice>
#include <QLineEdit>
#include <QSpinBox>
#include <QModelIndex>
#include <QPersistentModelIndex>
#include <QWidget>
#include <QColor>
#include <QPalette>
#include <QObject>
#include <QPaintEvent>
#include <QPainter>
#include <QPixmap>
#include <QPoint>
#include <QPointF>
#include <QImage>
#include <QList>
#include <QMap>
#include <QMetaObject>
#include <QMetaProperty>
#include <QMimeData>
#include <QRect>
#include <QRegion>
#include <QScrollBar>
#include <QSignalSpy>
#include <QString>
#include <QStyledItemDelegate>
#include <QStyleOptionViewItem>
#include <QTextDocument>
#include <QTest>
#include <QTimeLine>
#include <QToolTip>
#include <QUrl>
#include <QItemSelectionModel>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QItemSelection>
#include <QStringList>
#include <QUndoStack>
#include <QtEvents>

#include "includes/shared_ptr.h"
#include "core/memorydatabase.h"
#include "core/song.h"
#include "settings/settings.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmanager.h"
#include "collection/collectionplaylistitem.h"
#include "constants/appearancesettings.h"
#include "constants/playlistsettings.h"
#ifdef HAVE_MOODBAR
#  include "constants/moodbarsettings.h"
#  include "includes/shared_ptr.h"
#  include "moodbar/moodbaritemdelegate.h"
#  include "moodbar/moodbarloader.h"
#endif
#include "covermanager/albumcoverimageresult.h"
#include "covermanager/albumcoverloaderresult.h"
#include "playlist/playlist.h"
#include "playlist/playlistdelegatebase.h"
#include "playlist/playlistfilter.h"
#include "playlist/playlistheader.h"
#include "playlist/playlistview.h"
#include "playlist/ratingitemdelegate.h"
#include "playlist/textitemdelegate.h"

using namespace Qt::Literals::StringLiterals;

#ifdef HAVE_MOODBAR
using std::make_shared;
#endif

namespace {

void OpenHeaderContextMenu(PlaylistHeader *header, const QPoint &pos) {

  // The constructor with the reason is deprecated since Qt 6.13, where the constructor without it was added.
#if QT_VERSION >= QT_VERSION_CHECK(6, 13, 0)
  QContextMenuEvent event(pos, pos);
#else
  QContextMenuEvent event(QContextMenuEvent::Mouse, pos, pos);
#endif
  header->contextMenuEvent(&event);

}

class PlaylistViewTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // The album cover fills the whole playlist, without opacity or blur, so the color of the cover is the color in the middle of the playlist.
    Settings s;
    s.beginGroup(AppearanceSettings::kSettingsGroup);
    s.setValue(AppearanceSettings::kBackgroundImageType, static_cast<int>(AppearanceSettings::BackgroundImageType::Album));
    s.setValue(AppearanceSettings::kBackgroundImageStretch, true);
    s.setValue(AppearanceSettings::kBackgroundImageKeepAspectRatio, false);
    s.setValue(AppearanceSettings::kBackgroundImageBlurRadius, 0);
    s.setValue(AppearanceSettings::kBackgroundImageOpacityLevel, 100);
    s.endGroup();
  }

  void TearDown() override {
    Settings().remove(QLatin1String(AppearanceSettings::kSettingsGroup));
    Settings().remove(QLatin1String(PlaylistSettings::kSettingsGroup));
  }

  // The view needs a playlist when it's shown.
  // The header is hidden, since the rating delegate is only created by Init(), and the header uses it when the mouse enters.
  static void ShowView(Playlist *playlist, PlaylistView *view) {
    view->setModel(playlist->filter());
    view->SetPlaylist(playlist);
    view->setHeaderHidden(true);
    view->ReloadSettings();
    view->resize(300, 300);
    view->show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(view));
  }

  // Waits until the previous background image has faded out, without painting, since the fading is not painted while the window is minimized.
  static bool WaitForFade(PlaylistView *view) {
    const QTimeLine *fade_animation = view->findChild<QTimeLine*>();
    return fade_animation && QTest::qWaitFor([fade_animation]() { return fade_animation->state() == QTimeLine::State::NotRunning; }, 5000);
  }

  static Song MakeSong(const QString &album) {
    Song song;
    song.Init(u"Title"_s, u"Artist"_s, album, 123);
    // Songs are compared by the URL, a song without one is the same as no song.
    song.set_url(QUrl::fromLocalFile(u"/music/"_s + album + u".flac"_s));
    return song;
  }

  static void Play(PlaylistView *view, const Song &song, const QColor &color, const AlbumCoverLoaderResult::Type type = AlbumCoverLoaderResult::Type::Manual) {
    QImage image(100, 100, QImage::Format_ARGB32);
    image.fill(color);
    AlbumCoverImageResult album_cover;
    album_cover.image = image;
    const AlbumCoverLoaderResult result(type != AlbumCoverLoaderResult::Type::None, type, album_cover);
    QMetaObject::invokeMethod(view, "SongChanged", Qt::DirectConnection, Q_ARG(Song, song));
    QMetaObject::invokeMethod(view, "AlbumCoverLoaded", Qt::DirectConnection, Q_ARG(Song, song), Q_ARG(AlbumCoverLoaderResult, result));
  }

  static QColor BackgroundColor(PlaylistView *view) {
    const QImage image = view->viewport()->grab().toImage();
    return image.pixelColor(image.width() / 2, image.height() / 2);
  }

  static bool IsRed(const QColor &color) { return color.red() > color.green() + 100; }
  static bool IsGreen(const QColor &color) { return color.green() > color.red() + 100; }

  // A song which can be edited in the playlist, and a CUE track, which can't be edited.
  static Song MakeEditableSong(const QString &title) {
    Song song(Song::Source::LocalFile);
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl::fromLocalFile(u"/music/"_s + title + u".flac"_s));
    song.set_filetype(Song::FileType::FLAC);
    return song;
  }

  static Song MakeCueSong(const QString &title) {
    Song song = MakeEditableSong(title);
    song.set_cue_path(u"/music/"_s + title + u".cue"_s);
    return song;
  }

  // Only the title, artist and length columns are shown, the length can't be edited.
  static void ShowOnlyTitleArtistAndLength(PlaylistView *view) {
    QHeaderView *header = view->header();
    for (int column = 0; column < header->count(); ++column) {
      const Playlist::Column playlist_column = static_cast<Playlist::Column>(column);
      header->setSectionHidden(column, playlist_column != Playlist::Column::Title && playlist_column != Playlist::Column::Artist && playlist_column != Playlist::Column::Length);
    }
  }

  // Starts editing the cell, and returns the editor.
  static QWidget *Edit(PlaylistView *view, const QModelIndex &idx) {
    view->setCurrentIndex(idx);
    view->edit(idx);
    return view->indexWidget(idx);
  }

  // The current cell is edited when it has an editor, the editor is removed when editing ends.
  static bool IsEditing(PlaylistView *view) {
    return view->indexWidget(view->currentIndex()) != nullptr;
  }
};

// Regression test: when playback was stopped while the window was minimized, the cover of the album played before was shown before the cover of the next album, since the scaled cover is only updated when it's painted.
TEST_F(PlaylistViewTest, StoppedWhileMinimizedDoesNotFadeFromPreviousCover) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  Play(&view, MakeSong(u"First album"_s), Qt::red);
  ASSERT_TRUE(WaitForFade(&view));
  ASSERT_TRUE(IsRed(BackgroundColor(&view))) << BackgroundColor(&view).name().toStdString();

  // Nothing is painted while the window is minimized, it's still visible.
  view.setUpdatesEnabled(false);
  QMetaObject::invokeMethod(&view, "Stopped", Qt::DirectConnection);
  ASSERT_TRUE(WaitForFade(&view));
  view.setUpdatesEnabled(true);
  EXPECT_FALSE(IsRed(BackgroundColor(&view))) << BackgroundColor(&view).name().toStdString();

  // The fading starts with only the previous cover, which is none.
  Play(&view, MakeSong(u"Second album"_s), Qt::green);
  EXPECT_FALSE(IsRed(BackgroundColor(&view))) << BackgroundColor(&view).name().toStdString();

  ASSERT_TRUE(WaitForFade(&view));
  EXPECT_TRUE(IsGreen(BackgroundColor(&view))) << BackgroundColor(&view).name().toStdString();

}

// The cover fades from the cover of the album played before.
TEST_F(PlaylistViewTest, NewCoverFadesFromPreviousCover) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  Play(&view, MakeSong(u"First album"_s), Qt::red);
  ASSERT_TRUE(WaitForFade(&view));
  ASSERT_TRUE(IsRed(BackgroundColor(&view)));

  Play(&view, MakeSong(u"Second album"_s), Qt::green);
  EXPECT_TRUE(IsRed(BackgroundColor(&view))) << BackgroundColor(&view).name().toStdString();

  ASSERT_TRUE(WaitForFade(&view));
  EXPECT_TRUE(IsGreen(BackgroundColor(&view))) << BackgroundColor(&view).name().toStdString();

}

// A cover set again before the cover set before was painted keeps fading out the cover which is shown.
TEST_F(PlaylistViewTest, CoverChangedAgainBeforePaintKeepsFadingFromShownCover) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  Play(&view, MakeSong(u"First album"_s), Qt::red);
  ASSERT_TRUE(WaitForFade(&view));
  ASSERT_TRUE(IsRed(BackgroundColor(&view)));

  Play(&view, MakeSong(u"Second album"_s), Qt::green);
  Play(&view, MakeSong(u"Third album"_s), Qt::blue);
  EXPECT_TRUE(IsRed(BackgroundColor(&view))) << BackgroundColor(&view).name().toStdString();

  ASSERT_TRUE(WaitForFade(&view));
  const QColor color = BackgroundColor(&view);
  EXPECT_GT(color.blue(), color.red() + 100) << color.name().toStdString();

}

// The rows selected in the filtered view are removed from the playlist, also when they are not consecutive in the playlist.
TEST_F(PlaylistViewTest, RemoveSelectedRemovesFilteredRows) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  for (const QString &album : {u"Keep 1"_s, u"Drop 1"_s, u"Keep 2"_s, u"Drop 2"_s, u"Keep 3"_s, u"Drop 3"_s}) songs << MakeSong(album);
  playlist.InsertSongs(songs);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  const auto albums = [&playlist]() {
    QStringList ret;
    for (int row = 0; row < playlist.rowCount(); ++row) ret << playlist.item_at(row)->EffectiveMetadata().album();
    return ret;
  };

  playlist.filter()->SetFilterString(u"Drop"_s);
  ASSERT_EQ(3, playlist.filter()->rowCount());

  QItemSelection selection;
  selection.select(playlist.filter()->index(0, 0), playlist.filter()->index(0, 0));
  selection.select(playlist.filter()->index(2, 0), playlist.filter()->index(2, 0));
  view.selectionModel()->select(selection, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
  view.RemoveSelected();
  EXPECT_EQ(QStringList() << u"Keep 1"_s << u"Keep 2"_s << u"Drop 2"_s << u"Keep 3"_s, albums());
  EXPECT_EQ(1, playlist.filter()->rowCount());

  ASSERT_TRUE(playlist.undo_stack()->canUndo());
  EXPECT_EQ(u"remove 2 songs"_s, playlist.undo_stack()->undoText());
  playlist.undo_stack()->undo();
  EXPECT_EQ(QStringList() << u"Keep 1"_s << u"Drop 1"_s << u"Keep 2"_s << u"Drop 2"_s << u"Keep 3"_s << u"Drop 3"_s, albums());
  EXPECT_EQ(3, playlist.filter()->rowCount());

}

}  // namespace

#ifdef HAVE_MOODBAR

// Regression test: the playing row is drawn from a cached image, so it kept the moodbar of the old style when the style was changed.
TEST_F(PlaylistViewTest, PlayingRowIsPaintedAgainWhenMoodbarStyleChanges) {

  // Counts the rows it paints, without loading moodbars.
  class CountingMoodbarItemDelegate : public MoodbarItemDelegate {
   public:
    using MoodbarItemDelegate::MoodbarItemDelegate;
    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &idx) const override {
      Q_UNUSED(painter)
      Q_UNUSED(option)
      painted_rows_ << idx.row();
    }
    mutable QList<int> painted_rows_;
  };

  {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kShowBars, true);
    s.setValue(PlaylistSettings::kGlowEffect, false);
    s.endGroup();
    s.beginGroup(MoodbarSettings::kSettingsGroup);
    s.setValue(MoodbarSettings::kStyle, static_cast<int>(MoodbarSettings::Style::Normal));
    s.endGroup();
  }
  const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(MoodbarSettings::kSettingsGroup)); });

  // The moodbar cache is in a temporary directory, the cache location is from XDG_CACHE_HOME on Linux, and from the test location elsewhere.
  QTemporaryDir cache_dir;
  ASSERT_TRUE(cache_dir.isValid());
  const bool had_cache_home = qEnvironmentVariableIsSet("XDG_CACHE_HOME");
  const QByteArray old_cache_home = qgetenv("XDG_CACHE_HOME");
  qputenv("XDG_CACHE_HOME", cache_dir.path().toLocal8Bit());
  QStandardPaths::setTestModeEnabled(true);
  const auto restore_cache_location = qScopeGuard([had_cache_home, &old_cache_home]() {
    QStandardPaths::setTestModeEnabled(false);
    if (had_cache_home) {
      qputenv("XDG_CACHE_HOME", old_cache_home);
    }
    else {
      qunsetenv("XDG_CACHE_HOME");
    }
  });
  SharedPtr<MoodbarLoader> moodbar_loader = make_shared<MoodbarLoader>();

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeSong(u"First"_s) << MakeSong(u"Second"_s));
  playlist.set_current_row(0);

  PlaylistView view;
  CountingMoodbarItemDelegate *delegate = new CountingMoodbarItemDelegate(moodbar_loader, &view, &view);
  view.setItemDelegateForColumn(static_cast<int>(Playlist::Column::Moodbar), delegate);
  ShowView(&playlist, &view);
  if (HasFatalFailure()) return;
  // The moodbar column is first, so it's not outside of the view.
  const int moodbar_column = static_cast<int>(Playlist::Column::Moodbar);
  view.setColumnHidden(moodbar_column, false);
  view.header()->moveSection(view.header()->visualIndex(moodbar_column), 0);
  view.setColumnWidth(moodbar_column, 100);
  view.selectionModel()->clear();
  ASSERT_TRUE(QTest::qWaitFor([delegate]() { return delegate->painted_rows_.contains(0); }, 5000));

  // The playing row is drawn from the cached image now.
  delegate->painted_rows_.clear();
  view.viewport()->repaint();
  ASSERT_TRUE(delegate->painted_rows_.contains(1));
  ASSERT_FALSE(delegate->painted_rows_.contains(0));

  delegate->painted_rows_.clear();
  {
    Settings s;
    s.beginGroup(MoodbarSettings::kSettingsGroup);
    s.setValue(MoodbarSettings::kStyle, static_cast<int>(MoodbarSettings::Style::Happy));
    s.endGroup();
  }
  Q_EMIT moodbar_loader->StyleChanged();
  EXPECT_TRUE(QTest::qWaitFor([delegate]() { return delegate->painted_rows_.contains(0); }, 2000));

}

#endif  // HAVE_MOODBAR

// The explicit icon is shown before the title of songs marked as explicit when it's enabled, without changing the row height.
TEST_F(PlaylistViewTest, ExplicitIconIsShownBeforeTitle) {

  Song song_explicit = MakeEditableSong(u"Explicit"_s);
  song_explicit.set_explicit(true);
  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << song_explicit << MakeEditableSong(u"Clean"_s));

  PlaylistView view;
  TextItemDelegate *delegate = new TextItemDelegate(&view);
  view.setItemDelegateForColumn(static_cast<int>(Playlist::Column::Title), delegate);
  ShowView(&playlist, &view);
  if (HasFatalFailure()) return;
  view.selectionModel()->clear();

  const QModelIndex index_explicit = view.model()->index(0, static_cast<int>(Playlist::Column::Title));
  const QModelIndex index_clean = view.model()->index(1, static_cast<int>(Playlist::Column::Title));
  const auto cell = [&view](const QModelIndex &idx) { return view.viewport()->grab(view.visualRect(idx)).toImage(); };

  const QImage explicit_disabled = cell(index_explicit);
  const QImage clean_disabled = cell(index_clean);
  QStyleOptionViewItem option;
  option.initFrom(&view);
  const QSize size_disabled = delegate->sizeHint(option, index_explicit);

  delegate->set_show_explicit(true);
  EXPECT_NE(explicit_disabled, cell(index_explicit));
  EXPECT_EQ(clean_disabled, cell(index_clean));
  const QSize size_enabled = delegate->sizeHint(option, index_explicit);
  EXPECT_GT(size_enabled.width(), size_disabled.width());
  EXPECT_EQ(size_disabled.height(), size_enabled.height());

}

// Regression test: the pause icon is drawn at the start of the row regardless of the columns, and the explicit icon was drawn over it.
TEST_F(PlaylistViewTest, ExplicitIconIsShownAfterPauseIcon) {

  // Only the icons are shown in the column.
  Song song = MakeEditableSong(u" "_s);
  song.set_explicit(true);
  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << song);
  playlist.set_current_row(0);

  for (const bool show_bars : {true, false}) {
    SCOPED_TRACE(show_bars);
    {
      Settings s;
      s.beginGroup(PlaylistSettings::kSettingsGroup);
      s.setValue(PlaylistSettings::kShowBars, show_bars);
      s.setValue(PlaylistSettings::kGlowEffect, false);
      s.endGroup();
    }

    int icon_right = 0;
    const auto row_image = [&playlist, &icon_right](const bool show_explicit) {
      PlaylistView view;
      TextItemDelegate *delegate = new TextItemDelegate(&view);
      delegate->set_show_explicit(show_explicit);
      view.setItemDelegateForColumn(static_cast<int>(Playlist::Column::Title), delegate);
      ShowView(&playlist, &view);
      view.header()->moveSection(view.header()->visualIndex(static_cast<int>(Playlist::Column::Title)), 0);
      view.selectionModel()->clear();
      const QImage image = view.viewport()->grab(view.visualRect(view.model()->index(0, static_cast<int>(Playlist::Column::Title)))).toImage();
      icon_right = view.CurrentTrackIconRight();
      return image;
    };

    for (const bool paused : {true, false}) {
      SCOPED_TRACE(paused);
      if (paused) playlist.Paused();
      else playlist.Playing();
      const QImage image = row_image(false);
      const QImage image_explicit = row_image(true);
      ASSERT_GT(icon_right, 0);
      ASSERT_GT(image.deviceIndependentSize().width(), icon_right);
      EXPECT_NE(image, image_explicit);
      // The part with the play or pause icon is the same.
      const QRect rect(0, 0, static_cast<int>(icon_right * image.devicePixelRatio()), image.height());
      EXPECT_EQ(image.copy(rect), image_explicit.copy(rect));
    }
  }

}

// Regression test: the current track bar was created when the palette changed, also when the row height wasn't known yet, so the bar was created without pixmaps.
// When the bar was disabled, the row height was set when the current row was drawn without the bar, so when the bar was enabled, it was drawn with the empty pixmaps.
TEST_F(PlaylistViewTest, CurrentTrackBarDrawnAfterPaletteChange) {

  {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kShowBars, false);
    s.setValue(PlaylistSettings::kGlowEffect, false);
    s.endGroup();
  }

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeSong(u"Album"_s));
  playlist.set_current_row(0);

  const QPalette original_palette = QApplication::palette();
  PlaylistView view;
  // The bar is colored with the highlight color of the application palette.
  QPalette palette = original_palette;
  palette.setColor(QPalette::Highlight, Qt::red);
  QApplication::setPalette(palette);

  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) {
    QApplication::setPalette(original_palette);
    return;
  }

  // The selection is drawn with the highlight color too.
  view.selectionModel()->clear();

  // Returns true when the current row has the color of the bar.
  const auto row_has_bar = [&view, &playlist]() {
    const QRect row_rect = view.visualRect(playlist.filter()->index(0, 0));
    const QImage image = view.viewport()->grab().toImage();
    const qreal device_pixel_ratio = image.devicePixelRatio();
    const int y = static_cast<int>(row_rect.center().y() * device_pixel_ratio);
    for (int x = 0; x < image.width(); ++x) {
      if (IsRed(image.pixelColor(x, y))) return true;
    }
    return false;
  };

  EXPECT_FALSE(row_has_bar());

  {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kShowBars, true);
    s.endGroup();
  }
  view.ReloadSettings();
  EXPECT_TRUE(row_has_bar());

  QApplication::setPalette(original_palette);

}

// Regression test: the columns which can be edited were taken from the first row, when it couldn't be edited, like a CUE track, pressing Tab while editing another row crashed.
TEST_F(PlaylistViewTest, TabMovesToNextEditableColumnWhenFirstRowCantBeEdited) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeCueSong(u"CUE track"_s) << MakeEditableSong(u"Song"_s));
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  ShowOnlyTitleArtistAndLength(&view);

  const QModelIndex title_idx = playlist.filter()->index(1, static_cast<int>(Playlist::Column::Title));
  const QModelIndex artist_idx = playlist.filter()->index(1, static_cast<int>(Playlist::Column::Artist));

  QWidget *editor = Edit(&view, title_idx);
  ASSERT_NE(editor, nullptr);
  QTest::keyClick(editor, Qt::Key_Tab);
  EXPECT_EQ(view.currentIndex(), artist_idx);
  EXPECT_TRUE(IsEditing(&view));

  editor = view.indexWidget(artist_idx);
  ASSERT_NE(editor, nullptr);
  QTest::keyClick(editor, Qt::Key_Backtab, Qt::ShiftModifier);
  EXPECT_EQ(view.currentIndex(), title_idx);
  EXPECT_TRUE(IsEditing(&view));

}

// Tab in the last editable column continues in the next row, when that row can't be edited, editing ends.
TEST_F(PlaylistViewTest, TabEndsEditingBeforeRowWhichCantBeEdited) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeCueSong(u"First CUE track"_s) << MakeEditableSong(u"First song"_s) << MakeEditableSong(u"Second song"_s) << MakeCueSong(u"Second CUE track"_s));
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  ShowOnlyTitleArtistAndLength(&view);

  // From the last editable column of a row to the first editable column of the next row, and back.
  QWidget *editor = Edit(&view, playlist.filter()->index(1, static_cast<int>(Playlist::Column::Artist)));
  ASSERT_NE(editor, nullptr);
  QTest::keyClick(editor, Qt::Key_Tab);
  const QModelIndex second_song_title_idx = playlist.filter()->index(2, static_cast<int>(Playlist::Column::Title));
  EXPECT_EQ(view.currentIndex(), second_song_title_idx);
  EXPECT_TRUE(IsEditing(&view));

  editor = view.indexWidget(second_song_title_idx);
  ASSERT_NE(editor, nullptr);
  QTest::keyClick(editor, Qt::Key_Backtab, Qt::ShiftModifier);
  EXPECT_EQ(view.currentIndex(), playlist.filter()->index(1, static_cast<int>(Playlist::Column::Artist)));
  EXPECT_TRUE(IsEditing(&view));

  // The next row is a CUE track.
  editor = Edit(&view, playlist.filter()->index(2, static_cast<int>(Playlist::Column::Artist)));
  ASSERT_NE(editor, nullptr);
  QTest::keyClick(editor, Qt::Key_Tab);
  EXPECT_FALSE(IsEditing(&view));

  // The previous row is a CUE track.
  editor = Edit(&view, playlist.filter()->index(1, static_cast<int>(Playlist::Column::Title)));
  ASSERT_NE(editor, nullptr);
  QTest::keyClick(editor, Qt::Key_Backtab, Qt::ShiftModifier);
  EXPECT_FALSE(IsEditing(&view));

}

// Regression test: when the filter was cleared, or an edited song matched the filter again, the view was scrolled like when songs are added at the end.
TEST_F(PlaylistViewTest, OnlyScrollsToRowsAddedToPlaylist) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  for (int i = 0; i < 200; ++i) {
    // The tags of a stream are only changed in the playlist, no file is written.
    Song song(Song::Source::Stream);
    song.Init(u"Title"_s, i % 50 == 10 ? u"Match"_s : u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl(u"https://example.com/"_s + QString::number(i)));
    songs << song;
  }
  playlist.InsertSongs(songs);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  view.scrollToTop();

  playlist.filter()->SetFilterString(u"artist:Match"_s);
  ASSERT_EQ(4, playlist.filter()->rowCount());
  playlist.filter()->SetFilterString(QString());
  ASSERT_EQ(200, playlist.filter()->rowCount());
  // The view updates the scroll bar from the event loop.
  ASSERT_TRUE(QTest::qWaitFor([&view]() { return view.verticalScrollBar()->maximum() > 0; }, 5000));
  EXPECT_EQ(0, view.verticalScrollBar()->value());

  // The playing song is scrolled to right after the filter is cleared, see PlaylistContainer::UpdateFilter().
  playlist.set_current_row(100);
  playlist.filter()->SetFilterString(u"artist:Match"_s);
  ASSERT_EQ(4, playlist.filter()->rowCount());
  playlist.filter()->SetFilterString(QString());
  view.JumpToCurrentlyPlayingTrack();
  EXPECT_TRUE(view.viewport()->rect().contains(view.visualRect(playlist.filter()->index(100, 0)).center()));

  // The last song is shown again after an edit.
  const QModelIndex last_artist_idx = playlist.index(199, static_cast<int>(Playlist::Column::Artist));
  ASSERT_TRUE(playlist.setData(last_artist_idx, u"Other"_s, Qt::EditRole));
  playlist.filter()->SetFilterString(u"artist:Artist"_s);
  ASSERT_EQ(195, playlist.filter()->rowCount());
  view.scrollToTop();
  ASSERT_TRUE(playlist.setData(last_artist_idx, u"Artist"_s, Qt::EditRole));
  ASSERT_EQ(196, playlist.filter()->rowCount());
  QCoreApplication::processEvents();
  EXPECT_EQ(0, view.verticalScrollBar()->value());

  // Songs added at the end are scrolled to, also with a filter.
  playlist.InsertSongs(SongList() << songs.first());
  ASSERT_EQ(197, playlist.filter()->rowCount());
  EXPECT_TRUE(view.viewport()->rect().intersects(view.visualRect(playlist.filter()->index(196, static_cast<int>(Playlist::Column::Title)))));
  EXPECT_GT(view.verticalScrollBar()->value(), 0);

}

// The ranges of a selection are removed separately, they're undone as one step, but not together with an earlier removal.
TEST_F(PlaylistViewTest, RemoveSelectedIsOneUndoStep) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  for (const QString &album : {u"One"_s, u"Two"_s, u"Three"_s, u"Four"_s, u"Five"_s, u"Six"_s}) songs << MakeSong(album);
  playlist.InsertSongs(songs);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  const auto albums = [&playlist]() {
    QStringList ret;
    for (int row = 0; row < playlist.rowCount(); ++row) ret << playlist.item_at(row)->EffectiveMetadata().album();
    return ret;
  };

  // An earlier removal.
  ASSERT_TRUE(playlist.removeRows(5, 1));

  QItemSelection selection;
  selection.select(playlist.filter()->index(0, 0), playlist.filter()->index(0, 0));
  selection.select(playlist.filter()->index(2, 0), playlist.filter()->index(3, 0));
  view.selectionModel()->select(selection, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
  view.RemoveSelected();
  ASSERT_EQ(QStringList() << u"Two"_s << u"Five"_s, albums());

  ASSERT_TRUE(playlist.undo_stack()->canUndo());
  EXPECT_EQ(u"remove 3 songs"_s, playlist.undo_stack()->undoText());
  playlist.undo_stack()->undo();
  EXPECT_EQ(QStringList() << u"One"_s << u"Two"_s << u"Three"_s << u"Four"_s << u"Five"_s, albums());

  ASSERT_TRUE(playlist.undo_stack()->canUndo());
  EXPECT_EQ(u"remove 1 songs"_s, playlist.undo_stack()->undoText());
  playlist.undo_stack()->undo();
  EXPECT_EQ(QStringList() << u"One"_s << u"Two"_s << u"Three"_s << u"Four"_s << u"Five"_s << u"Six"_s, albums());

}

// Regression test: when the edit removed the row from the filtered playlist, the selection had changed when the editing finished, so the value was not set for the other selected songs.
TEST_F(PlaylistViewTest, EditedSelectionIsKeptWhenEditedRowIsFilteredOut) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  for (const QString &artist : {u"Other"_s, u"Artist"_s, u"Artist"_s, u"Artist"_s, u"Artist"_s}) {
    // The tags of a stream are only changed in the playlist, no file is written.
    Song song(Song::Source::Stream);
    song.Init(u"Title"_s, artist, u"Album"_s, 123);
    song.set_url(QUrl(u"https://example.com/"_s + QString::number(songs.count())));
    songs << song;
  }
  playlist.InsertSongs(songs);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  ShowOnlyTitleArtistAndLength(&view);

  playlist.filter()->SetFilterString(u"artist:Artist"_s);
  ASSERT_EQ(4, playlist.filter()->rowCount());

  const QModelIndex idx = playlist.filter()->index(1, static_cast<int>(Playlist::Column::Artist));
  QWidget *editor = Edit(&view, idx);
  ASSERT_NE(editor, nullptr);
  QItemSelection selection;
  selection.select(playlist.filter()->index(0, 0), playlist.filter()->index(2, 0));
  view.selectionModel()->select(selection, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
  ASSERT_EQ(view.currentIndex(), idx);
  EXPECT_FALSE(view.is_committing_edit());

  int finished = 0;
  QList<int> edited_rows;
  QObject::connect(&playlist, &Playlist::EditingFinished, &view, [&view, &finished, &edited_rows]() {
    ++finished;
    EXPECT_TRUE(view.is_committing_edit());
    const QList<QPersistentModelIndex> edited_selection = view.edited_selection();
    for (const QPersistentModelIndex &source_index : edited_selection) edited_rows << source_index.row();
  });
  QTest::keyClick(editor, Qt::Key_A, Qt::ControlModifier);
  QTest::keyClicks(editor, u"New"_s);
  QTest::keyClick(editor, Qt::Key_Return);
  // The delegate finishes editing with the Return key from the event loop.
  ASSERT_TRUE(QTest::qWaitFor([&finished]() { return finished > 0; }, 5000));

  EXPECT_EQ(1, finished);
  EXPECT_EQ(3, playlist.filter()->rowCount());
  // The rows of the playlist, not of the filter.
  std::sort(edited_rows.begin(), edited_rows.end());
  EXPECT_EQ(QList<int>() << 1 << 2 << 3, edited_rows);
  EXPECT_FALSE(view.is_committing_edit());
  EXPECT_TRUE(view.edited_selection().isEmpty());

}

// Regression test: when the playing track is selected automatically, and the next song started while editing, the unfinished text was saved, and the selection was already the next song, so the text was also saved for that song when editing from the menu.
TEST_F(PlaylistViewTest, SongChangeDoesNotEndEditing) {

  Settings s;
  s.beginGroup(PlaylistSettings::kSettingsGroup);
  s.setValue(PlaylistSettings::kSelectTrack, true);
  s.endGroup();

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  for (int i = 0; i < 4; ++i) {
    // The tags of a stream are only changed in the playlist, no file is written.
    Song song(Song::Source::Stream);
    song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl(u"https://example.com/"_s + QString::number(i)));
    songs << song;
  }
  playlist.InsertSongs(songs);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  ShowOnlyTitleArtistAndLength(&view);

  const auto play = [&playlist, &view](const int row) {
    playlist.set_current_row(row);
    QMetaObject::invokeMethod(&view, "SongChanged", Qt::DirectConnection, Q_ARG(Song, playlist.current_item_metadata()));
  };

  play(2);
  EXPECT_EQ(2, view.currentIndex().row());

  int finished = 0;
  QObject::connect(&playlist, &Playlist::EditingFinished, &view, [&finished]() { ++finished; });
  const QModelIndex idx = playlist.filter()->index(0, static_cast<int>(Playlist::Column::Artist));
  QWidget *editor = Edit(&view, idx);
  ASSERT_NE(editor, nullptr);
  QTest::keyClick(editor, Qt::Key_A, Qt::ControlModifier);
  QTest::keyClicks(editor, u"Ne"_s);

  play(3);
  EXPECT_EQ(0, finished);
  EXPECT_EQ(u"Artist"_s, playlist.item_at(0)->EffectiveMetadata().artist());
  EXPECT_EQ(idx, view.currentIndex());
  ASSERT_EQ(editor, view.indexWidget(idx));

  // Editing continues with the text which was already typed.
  QTest::keyClicks(editor, u"w"_s);
  QTest::keyClick(editor, Qt::Key_Return);
  // The delegate finishes editing with the Return key from the event loop.
  ASSERT_TRUE(QTest::qWaitFor([&finished]() { return finished > 0; }, 5000));
  EXPECT_EQ(1, finished);
  EXPECT_EQ(u"New"_s, playlist.item_at(0)->EffectiveMetadata().artist());
  EXPECT_EQ(u"Artist"_s, playlist.item_at(3)->EffectiveMetadata().artist());

  // The playing track is selected again when not editing.
  ASSERT_TRUE(QTest::qWaitFor([&view]() { return !IsEditing(&view); }, 5000));
  play(1);
  EXPECT_EQ(1, view.currentIndex().row());

}

// Regression test: when the playing track is selected automatically, the playlist was scrolled to it also just after the user scrolled, and this was handled as a scroll by the user, so the playlist didn't follow the playing track afterwards.
TEST_F(PlaylistViewTest, SelectingPlayingTrackDoesNotScrollWhileBrowsing) {

  Settings s;
  s.beginGroup(PlaylistSettings::kSettingsGroup);
  s.setValue(PlaylistSettings::kSelectTrack, true);
  s.endGroup();

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  for (int i = 0; i < 200; ++i) songs << MakeSong(QString::number(i));
  playlist.InsertSongs(songs);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  // This is connected through the playlist manager in the application.
  QObject::connect(&playlist, &Playlist::CurrentSongChanged, &view, [&view](const Song &song) {
    QMetaObject::invokeMethod(&view, "SongChanged", Qt::DirectConnection, Q_ARG(Song, song));
  });
  const auto row_position = [&view](const int row) { return view.visualRect(view.model()->index(row, static_cast<int>(Playlist::Column::Title))).center().y(); };
  const auto is_centered = [&view, row_position](const int row) { return std::abs(row_position(row) - view.viewport()->height() / 2) < view.viewport()->height() / 4; };

  // The user didn't scroll, so each playing track is shown in the middle, not at the edge.
  playlist.set_current_row(50, Playlist::AutoScroll::Maybe);
  EXPECT_EQ(50, view.currentIndex().row());
  EXPECT_TRUE(is_centered(50)) << row_position(50);
  playlist.set_current_row(100, Playlist::AutoScroll::Maybe);
  EXPECT_EQ(100, view.currentIndex().row());
  EXPECT_TRUE(is_centered(100)) << row_position(100);

  // The user scrolls, the next track is selected, but the playlist stays where it is.
  view.verticalScrollBar()->setValue(10);
  playlist.set_current_row(150, Playlist::AutoScroll::Maybe);
  EXPECT_EQ(150, view.currentIndex().row());
  EXPECT_TRUE(view.selectionModel()->isRowSelected(150, QModelIndex()));
  EXPECT_EQ(10, view.verticalScrollBar()->value());

  // The user skips to a track.
  playlist.set_current_row(151, Playlist::AutoScroll::Always);
  EXPECT_EQ(151, view.currentIndex().row());
  EXPECT_TRUE(is_centered(151)) << row_position(151);

  // The keyboard still scrolls to the current row.
  view.verticalScrollBar()->setValue(10);
  view.setCurrentIndex(view.model()->index(150, 0));
  EXPECT_TRUE(view.viewport()->rect().contains(0, row_position(150)));

}

// Regression test: when the playing track is selected automatically, it was also selected again when only its metadata changed, like the title of a stream, so the selection was lost.
TEST_F(PlaylistViewTest, MetadataChangeDoesNotSelectPlayingTrackAgain) {

  Settings s;
  s.beginGroup(PlaylistSettings::kSettingsGroup);
  s.setValue(PlaylistSettings::kSelectTrack, true);
  s.endGroup();

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  for (int i = 0; i < 4; ++i) {
    Song song(Song::Source::Stream);
    song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl(u"https://example.com/"_s + QString::number(i)));
    songs << song;
  }
  playlist.InsertSongs(songs);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  // This is connected through the playlist manager in the application.
  int changes = 0;
  QObject::connect(&playlist, &Playlist::CurrentSongChanged, &view, [&view, &changes](const Song &song) {
    ++changes;
    QMetaObject::invokeMethod(&view, "SongChanged", Qt::DirectConnection, Q_ARG(Song, song));
  });
  const auto selected_rows = [&view]() {
    QList<int> rows;
    const QModelIndexList indexes = view.selectionModel()->selectedRows();
    for (const QModelIndex &idx : indexes) rows << idx.row();
    std::sort(rows.begin(), rows.end());
    return rows;
  };
  const auto select_rows = [&view](const int first, const int last) {
    view.selectionModel()->setCurrentIndex(view.model()->index(first, 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    view.selectionModel()->select(QItemSelection(view.model()->index(first, 0), view.model()->index(last, 0)), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
  };

  playlist.set_current_row(0);
  ASSERT_EQ(1, changes);
  EXPECT_EQ(QList<int>() << 0, selected_rows());

  // The stream has a new title.
  select_rows(2, 3);
  Song song = playlist.current_item_metadata();
  song.set_title(u"New title"_s);
  playlist.UpdateItemMetadata(playlist.current_item(), song, true);
  ASSERT_EQ(2, changes);
  EXPECT_EQ(QList<int>() << 2 << 3, selected_rows());
  EXPECT_EQ(2, view.currentIndex().row());

  // The next track is selected.
  playlist.set_current_row(1);
  ASSERT_EQ(3, changes);
  EXPECT_EQ(QList<int>() << 1, selected_rows());

  // The track is started again while it's playing.
  select_rows(2, 3);
  playlist.set_current_row(1, Playlist::AutoScroll::Maybe, false, true);
  ASSERT_EQ(4, changes);
  EXPECT_EQ(QList<int>() << 2 << 3, selected_rows());

  // The same track is selected when it's played again after it was stopped, which the player does like this.
  playlist.set_current_row(-1);
  QMetaObject::invokeMethod(&view, "Stopped", Qt::DirectConnection);
  EXPECT_EQ(QList<int>() << 2 << 3, selected_rows());
  playlist.set_current_row(1);
  ASSERT_EQ(5, changes);
  EXPECT_EQ(QList<int>() << 1, selected_rows());

}

// Regression test: when the edited row was updated, like when the edited song was paused or the next song started, the editor was set to the old value again, so the text which was typed was lost.
TEST_F(PlaylistViewTest, RowUpdateKeepsTypedText) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  for (int i = 0; i < 2; ++i) {
    // The tags of a stream are only changed in the playlist, no file is written.
    Song song(Song::Source::Stream);
    song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl(u"https://example.com/"_s + QString::number(i)));
    song.set_track(3);
    songs << song;
  }
  playlist.InsertSongs(songs);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  ShowOnlyTitleArtistAndLength(&view);
  view.header()->setSectionHidden(static_cast<int>(Playlist::Column::Track), false);
  // The base class of the delegates, which are only created by Init().
  view.setItemDelegate(new PlaylistDelegateBase(&view));

  const QModelIndex artist_index = playlist.filter()->index(0, static_cast<int>(Playlist::Column::Artist));
  QLineEdit *artist_editor = qobject_cast<QLineEdit*>(Edit(&view, artist_index));
  ASSERT_NE(artist_editor, nullptr);
  EXPECT_EQ(u"Artist"_s, artist_editor->text());
  ASSERT_EQ(u"Artist"_s, artist_editor->selectedText());

  // The text is still selected, so typing replaces it.
  playlist.set_current_row(0);
  EXPECT_EQ(u"Artist"_s, artist_editor->selectedText());
  QTest::keyClicks(artist_editor, u"Ne"_s);
  playlist.set_current_row(1);
  EXPECT_EQ(u"Ne"_s, artist_editor->text());
  QTest::keyClicks(artist_editor, u"w"_s);
  QTest::keyClick(artist_editor, Qt::Key_Return);
  // The delegate finishes editing with the Return key from the event loop.
  ASSERT_TRUE(QTest::qWaitFor([&view]() { return !IsEditing(&view); }, 5000));
  EXPECT_EQ(u"New"_s, playlist.item_at(0)->EffectiveMetadata().artist());

  // A number is edited with a spin box.
  QSpinBox *track_editor = qobject_cast<QSpinBox*>(Edit(&view, playlist.filter()->index(0, static_cast<int>(Playlist::Column::Track))));
  ASSERT_NE(track_editor, nullptr);
  EXPECT_EQ(3, track_editor->value());
  track_editor->selectAll();
  QTest::keyClicks(track_editor, u"1"_s);
  playlist.set_current_row(0);
  QTest::keyClicks(track_editor, u"2"_s);
  EXPECT_EQ(12, track_editor->value());
  QTest::keyClick(track_editor, Qt::Key_Escape);
  ASSERT_TRUE(QTest::qWaitFor([&view]() { return !IsEditing(&view); }, 5000));

  // A new value is shown when nothing was typed, but doesn't replace typed text.
  const int title_column = static_cast<int>(Playlist::Column::Title);
  QLineEdit *title_editor = qobject_cast<QLineEdit*>(Edit(&view, playlist.filter()->index(0, title_column)));
  ASSERT_NE(title_editor, nullptr);
  ASSERT_TRUE(playlist.setData(playlist.index(0, title_column), u"Updated"_s, Qt::EditRole));
  EXPECT_EQ(u"Updated"_s, title_editor->text());
  title_editor->selectAll();
  QTest::keyClicks(title_editor, u"Typed"_s);
  ASSERT_TRUE(playlist.setData(playlist.index(0, title_column), u"Updated again"_s, Qt::EditRole));
  EXPECT_EQ(u"Typed"_s, title_editor->text());

}

// Regression test: the tooltip of a comment without a line break showed escaped characters like "&amp;", and tags in the other columns were used as HTML.
TEST_F(PlaylistViewTest, ToolTipShowsTextAsItIs) {

  const QString long_text = u" is a text which is too long for the column"_s;
  const QStringList texts = QStringList({ u"Simon & Garfunkel \"quoted\""_s + long_text, u"1 < 2 &amp;"_s + long_text, u"Song <i>live</i>"_s + long_text, u"Plain"_s + long_text });

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  for (const QString &text : texts) {
    Song song(Song::Source::Stream);
    song.Init(text, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl(u"https://example.com/"_s + QString::number(songs.count())));
    song.set_comment(text);
    songs << song;
  }
  songs[3].set_comment(texts[0] + u"\nSecond & last line"_s);
  playlist.InsertSongs(songs);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  PlaylistDelegateBase delegate(&view);

  // Returns the text of the tooltip as it's shown.
  const auto tooltip = [&view, &delegate](const int row, const Playlist::Column column) {
    const QModelIndex idx = view.model()->index(row, static_cast<int>(column));
    QToolTip::showText(QPoint(), QString());
    QHelpEvent event(QEvent::ToolTip, QPoint(10, 10), view.viewport()->mapToGlobal(QPoint(10, 10)));
    delegate.helpEvent(&event, &view, QStyleOptionViewItem(), idx);
    const QString text = QToolTip::isVisible() ? QToolTip::text() : QString();
    if (!Qt::mightBeRichText(text)) return text;
    QTextDocument document;
    document.setHtml(text);
    return document.toPlainText();
  };

  for (int row = 0; row < songs.count(); ++row) {
    SCOPED_TRACE(row);
    EXPECT_EQ(songs[row].title(), tooltip(row, Playlist::Column::Title));
    EXPECT_EQ(songs[row].comment(), tooltip(row, Playlist::Column::Comment));
  }

}

// Regression test: the editor held 32767 characters, so a longer comment was cut off when the editor was closed, also without changes.
TEST_F(PlaylistViewTest, EditorKeepsLongValue) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  Song song(Song::Source::Stream);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl(u"https://example.com/stream"_s));
  const QString comment(40000, u'x');
  song.set_comment(comment);
  playlist.InsertSongs(SongList() << song);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  PlaylistDelegateBase delegate(&view);

  const QModelIndex idx = view.model()->index(0, static_cast<int>(Playlist::Column::Comment));
  QWidget *editor = delegate.createEditor(view.viewport(), QStyleOptionViewItem(), idx);
  ASSERT_TRUE(editor);
  delegate.setEditorData(editor, idx);
  EXPECT_EQ(comment, editor->property(editor->metaObject()->userProperty().name()).toString());
  delegate.setModelData(editor, view.model(), idx);
  EXPECT_EQ(comment, playlist.item_at(0)->EffectiveMetadata().comment());
  delete editor;

}

// Regression test: when the edit removed the row from the filtered playlist, Tab continued editing in another song, so the next value was written to the wrong song.
TEST_F(PlaylistViewTest, TabEndsEditingWhenEditedRowIsFilteredOut) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  for (const QString &title : {u"One"_s, u"Two"_s, u"Three"_s}) {
    // The tags of a stream are only changed in the playlist, no file is written.
    Song song(Song::Source::Stream);
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl(u"https://example.com/"_s + title));
    songs << song;
  }
  playlist.InsertSongs(songs);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  ShowOnlyTitleArtistAndLength(&view);

  const int artist_column = static_cast<int>(Playlist::Column::Artist);
  const auto edit_artist = [&view, &playlist](const int row, const QString &artist, const Qt::Key key, const Qt::KeyboardModifiers modifiers) {
    QWidget *editor = Edit(&view, playlist.filter()->index(row, artist_column));
    ASSERT_NE(editor, nullptr);
    QTest::keyClick(editor, Qt::Key_A, Qt::ControlModifier);
    QTest::keyClicks(editor, artist);
    QTest::keyClick(editor, key, modifiers);
  };

  playlist.filter()->SetFilterString(u"artist:Artist"_s);
  ASSERT_EQ(3, playlist.filter()->rowCount());

  // The row is still shown, editing continues in the next row.
  edit_artist(0, u"Artist 1"_s, Qt::Key_Tab, Qt::NoModifier);
  if (::testing::Test::HasFatalFailure()) return;
  ASSERT_EQ(3, playlist.filter()->rowCount());
  EXPECT_EQ(view.currentIndex(), playlist.filter()->index(1, static_cast<int>(Playlist::Column::Title)));
  EXPECT_TRUE(IsEditing(&view));

  // The row is no longer shown.
  edit_artist(1, u"Other"_s, Qt::Key_Tab, Qt::NoModifier);
  if (::testing::Test::HasFatalFailure()) return;
  EXPECT_EQ(u"Other"_s, playlist.item_at(1)->EffectiveMetadata().artist());
  ASSERT_EQ(2, playlist.filter()->rowCount());
  EXPECT_FALSE(IsEditing(&view));

  edit_artist(1, u"Other"_s, Qt::Key_Backtab, Qt::ShiftModifier);
  if (::testing::Test::HasFatalFailure()) return;
  EXPECT_EQ(u"Other"_s, playlist.item_at(2)->EffectiveMetadata().artist());
  ASSERT_EQ(1, playlist.filter()->rowCount());
  EXPECT_FALSE(IsEditing(&view));

  // The remaining song can still be edited.
  edit_artist(0, u"Artist 2"_s, Qt::Key_Backtab, Qt::ShiftModifier);
  if (::testing::Test::HasFatalFailure()) return;
  EXPECT_EQ(u"Artist 2"_s, playlist.item_at(0)->EffectiveMetadata().artist());
  EXPECT_EQ(view.currentIndex(), playlist.filter()->index(0, static_cast<int>(Playlist::Column::Title)));
  EXPECT_TRUE(IsEditing(&view));

}

// Regression test: when rows which are not consecutive were removed, the first row became the current row, so the view scrolled to the top, and the keyboard continued from there instead of from the selected row.
TEST_F(PlaylistViewTest, RemoveSelectedMakesNextRowCurrent) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  for (int i = 0; i < 200; ++i) songs << MakeSong(QString::number(i));
  playlist.InsertSongs(songs);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  // Several rows can be selected in the playlist, this is set in playlistcontainer.ui.
  view.setSelectionMode(QAbstractItemView::ExtendedSelection);

  const int title_column = static_cast<int>(Playlist::Column::Title);

  // Removes the rows, the last row is the current row, like when they were selected with the mouse.
  const auto remove_rows = [&view](const QList<int> &rows) {
    view.selectionModel()->clear();
    for (const int row : rows) {
      view.selectionModel()->setCurrentIndex(view.model()->index(row, title_column), QItemSelectionModel::Select | QItemSelectionModel::Rows);
    }
    view.RemoveSelected();
  };
  // The album of the current row, when it's the only selected row, and it's shown.
  const auto current_album = [&view, &playlist]() {
    const QModelIndex current = view.currentIndex();
    const QModelIndexList selected_rows = view.selectionModel()->selectedRows();
    if (!current.isValid() || selected_rows.count() != 1 || selected_rows.first().row() != current.row()) return QString();
    if (!view.viewport()->rect().intersects(view.visualRect(current))) return QString();
    return playlist.item_at(current.row())->EffectiveMetadata().album();
  };

  // Rows which are not consecutive.
  remove_rows(QList<int>() << 100 << 110);
  EXPECT_EQ(u"111"_s, current_album());
  EXPECT_EQ(title_column, view.currentIndex().column());

  QTest::keyClick(&view, Qt::Key_Down);
  EXPECT_EQ(u"112"_s, current_album());

  // Consecutive rows.
  remove_rows(QList<int>() << 50 << 51);
  EXPECT_EQ(u"52"_s, current_album());

  // The first rows.
  remove_rows(QList<int>() << 0 << 2);
  EXPECT_EQ(u"3"_s, current_album());
  remove_rows(QList<int>() << 0);
  EXPECT_EQ(u"3"_s, current_album());

  // There is no row after the last row, the new last row is selected.
  remove_rows(QList<int>() << 10 << playlist.rowCount() - 1);
  EXPECT_EQ(u"198"_s, current_album());

  // All rows.
  view.selectAll();
  view.RemoveSelected();
  EXPECT_EQ(0, playlist.rowCount());
  EXPECT_FALSE(view.currentIndex().isValid());
  EXPECT_FALSE(view.selectionModel()->hasSelection());

}

namespace {

// Showing the header menu sends a leave event, which uses the rating delegate, and that is only created by Init().
class TestPlaylistView : public PlaylistView {
 protected:
  void leaveEvent(QEvent *event) override { Q_UNUSED(event) }
};

}  // namespace

// Regression test: a column hidden with "Hide" in the header menu was shown again when switching to another playlist, when the columns were not stretched.
TEST_F(PlaylistViewTest, ColumnHiddenFromMenuStaysHiddenInOtherPlaylist) {

  Playlist first_playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  Playlist second_playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 2);
  TestPlaylistView view;
  ShowView(&first_playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  PlaylistHeader *header = view.findChild<PlaylistHeader*>();
  ASSERT_NE(nullptr, header);
  const int title_column = static_cast<int>(Playlist::Column::Title);
  const int artist_column = static_cast<int>(Playlist::Column::Artist);
  const int length_column = static_cast<int>(Playlist::Column::Length);
  header->SetStretchEnabled(false);
  ShowOnlyTitleArtistAndLength(&view);
  for (const int column : {title_column, artist_column, length_column}) {
    header->resizeSection(column, 90);
  }

  const auto hide_from_menu = [header](const int column) {
    const QPoint position(header->sectionViewportPosition(column) + header->sectionSize(column) / 2, 1);
    OpenHeaderContextMenu(header, position);
    if (QWidget *menu = QApplication::activePopupWidget()) menu->close();
    QMetaObject::invokeMethod(header, "HideCurrent", Qt::DirectConnection);
  };
  const auto switch_playlist = [&view](Playlist *playlist) {
    view.setModel(playlist->filter());
    view.SetPlaylist(playlist);
  };

  hide_from_menu(artist_column);
  ASSERT_TRUE(header->isSectionHidden(artist_column));
  switch_playlist(&second_playlist);
  EXPECT_TRUE(header->isSectionHidden(artist_column));
  EXPECT_FALSE(header->isSectionHidden(title_column));
  EXPECT_FALSE(header->isSectionHidden(length_column));

  // The last visible column can't be hidden.
  hide_from_menu(length_column);
  hide_from_menu(title_column);
  switch_playlist(&first_playlist);
  EXPECT_TRUE(header->isSectionHidden(length_column));
  EXPECT_FALSE(header->isSectionHidden(title_column));

}

// Regression test: "Lock rating" wasn't updated when the header menu was opened outside the columns, so it was shown the first time, and after opening the menu on the rating column.
TEST_F(PlaylistViewTest, HeaderMenuOnlyHasLockRatingForRatingColumn) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  TestPlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  PlaylistHeader *header = view.findChild<PlaylistHeader*>();
  ASSERT_NE(nullptr, header);
  const int title_column = static_cast<int>(Playlist::Column::Title);
  const int rating_column = static_cast<int>(Playlist::Column::Rating);
  header->SetStretchEnabled(false);
  for (int i = 0; i < header->count(); ++i) {
    header->setSectionHidden(i, i != title_column && i != rating_column);
  }
  header->resizeSection(title_column, 90);
  header->resizeSection(rating_column, 90);

  const auto has_lock_rating = [header](const int x) {
    OpenHeaderContextMenu(header, QPoint(x, 1));
    QWidget *menu = QApplication::activePopupWidget();
    EXPECT_NE(nullptr, menu);
    if (!menu) return false;
    bool visible = false;
    const QList<QAction*> actions = menu->actions();
    for (const QAction *action : actions) {
      if (action->text() == "&Lock rating"_L1) visible = action->isVisible();
    }
    menu->close();
    return visible;
  };
  const auto column_x = [header](const int column) { return header->sectionViewportPosition(column) + header->sectionSize(column) / 2; };
  const int outside_x = header->length() + 10;
  ASSERT_EQ(-1, header->logicalIndexAt(outside_x));

  EXPECT_FALSE(has_lock_rating(outside_x));
  EXPECT_TRUE(has_lock_rating(column_x(rating_column)));
  EXPECT_FALSE(has_lock_rating(outside_x));
  EXPECT_FALSE(has_lock_rating(column_x(title_column)));

}

// Regression test: without moodbar support, the mood column was missing in the header menu, instead of the moodbar column, which is always empty then.
TEST_F(PlaylistViewTest, HeaderMenuHasMoodColumn) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  TestPlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  PlaylistHeader *header = view.findChild<PlaylistHeader*>();
  ASSERT_NE(nullptr, header);
  OpenHeaderContextMenu(header, QPoint(1, 1));
  QWidget *menu = QApplication::activePopupWidget();
  ASSERT_NE(nullptr, menu);
  QStringList titles;
  const QList<QAction*> actions = menu->actions();
  for (const QAction *action : actions) titles << action->text();
  menu->close();

  EXPECT_TRUE(titles.contains(Playlist::column_name(Playlist::Column::Title)));
  EXPECT_TRUE(titles.contains(Playlist::column_name(Playlist::Column::Mood)));
#ifdef HAVE_MOODBAR
  EXPECT_TRUE(titles.contains(Playlist::column_name(Playlist::Column::Moodbar)));
#else
  EXPECT_FALSE(titles.contains(Playlist::column_name(Playlist::Column::Moodbar)));
#endif

}

// Regression test: the header was included in the visible area, so the playlist was not scrolled to the playing track when it was just below the last visible row.
TEST_F(PlaylistViewTest, JumpToCurrentlyPlayingTrackShowsRowBelowLastVisibleRow) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  for (int i = 0; i < 200; ++i) songs << MakeSong(QString::number(i));
  playlist.InsertSongs(songs);
  TestPlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  view.setHeaderHidden(false);
  QCoreApplication::processEvents();

  const auto row_rect = [&view](const int row) { return view.visualRect(view.model()->index(row, 0)); };
  const auto row_is_shown = [&view, row_rect](const int row) { return view.viewport()->rect().contains(row_rect(row)); };

  ASSERT_EQ(0, view.verticalScrollBar()->value());
  ASSERT_TRUE(row_is_shown(0));
  int row = 0;
  while (row < playlist.rowCount() && row_is_shown(row)) ++row;
  ASSERT_LT(row, playlist.rowCount());
  // The row is not fully shown, but it would be if the header was part of the visible area.
  ASSERT_GT(row_rect(row).bottom(), view.viewport()->rect().bottom());
  ASSERT_TRUE(view.rect().contains(row_rect(row)));

  // A row which is shown is not scrolled to.
  playlist.set_current_row(row - 1, Playlist::AutoScroll::Never);
  view.JumpToCurrentlyPlayingTrack();
  EXPECT_EQ(0, view.verticalScrollBar()->value());

  playlist.set_current_row(row, Playlist::AutoScroll::Never);
  ASSERT_EQ(0, view.verticalScrollBar()->value());
  view.JumpToCurrentlyPlayingTrack();
  EXPECT_GT(view.verticalScrollBar()->value(), 0);
  EXPECT_TRUE(row_is_shown(row));

}

// Regression test: scrolling to songs added at the end of the playlist was handled as a scroll by the user, so the playlist didn't follow the playing song afterwards.
TEST_F(PlaylistViewTest, PlayingSongIsFollowedAfterAddingSongs) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  for (int i = 0; i < 200; ++i) songs << MakeSong(QString::number(i));
  playlist.InsertSongs(songs);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  const auto row_is_shown = [&view](const int row) { return view.viewport()->rect().intersects(view.visualRect(view.model()->index(row, static_cast<int>(Playlist::Column::Title)))); };

  playlist.set_current_row(50, Playlist::AutoScroll::Maybe);
  ASSERT_TRUE(row_is_shown(50));

  // The added songs are shown, until the next song is played.
  playlist.InsertSongs(songs);
  EXPECT_TRUE(row_is_shown(200));
  EXPECT_FALSE(row_is_shown(50));
  playlist.set_current_row(51, Playlist::AutoScroll::Maybe);
  EXPECT_TRUE(row_is_shown(51));

  // The playlist is still not scrolled to the next song just after the user scrolled, also when songs were added.
  view.verticalScrollBar()->setValue(100);
  playlist.InsertSongs(songs);
  ASSERT_TRUE(row_is_shown(400));
  playlist.set_current_row(52, Playlist::AutoScroll::Maybe);
  EXPECT_TRUE(row_is_shown(400));
  EXPECT_FALSE(row_is_shown(52));

}

// Regression test: when the view was enlarged, or songs were removed, while the playlist was scrolled to the end, it was handled as a scroll by the user, so the playlist didn't follow the playing song afterwards.
TEST_F(PlaylistViewTest, PlayingSongIsFollowedAfterScrollRangeChange) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  for (int i = 0; i < 200; ++i) songs << MakeSong(QString::number(i));
  playlist.InsertSongs(songs);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  const auto row_is_shown = [&view](const int row) { return view.viewport()->rect().intersects(view.visualRect(view.model()->index(row, static_cast<int>(Playlist::Column::Title)))); };
  // Scrolls to the end of the playlist without the user.
  const auto play_last_song = [&playlist, &view]() {
    playlist.set_current_row(playlist.rowCount() - 1, Playlist::AutoScroll::Always);
    return view.verticalScrollBar()->value() > 0 && view.verticalScrollBar()->value() == view.verticalScrollBar()->maximum();
  };

  for (const QAbstractItemView::ScrollMode scroll_mode : {QAbstractItemView::ScrollPerItem, QAbstractItemView::ScrollPerPixel}) {
    view.setVerticalScrollMode(scroll_mode);
    view.resize(300, 300);
    QCoreApplication::processEvents();

    // The view is enlarged.
    ASSERT_TRUE(play_last_song());
    int scroll_position = view.verticalScrollBar()->value();
    view.resize(300, 600);
    QCoreApplication::processEvents();
    ASSERT_LT(view.verticalScrollBar()->value(), scroll_position);
    ASSERT_FALSE(row_is_shown(50));
    playlist.set_current_row(50, Playlist::AutoScroll::Maybe);
    EXPECT_TRUE(row_is_shown(50));

    // Songs are removed.
    ASSERT_TRUE(play_last_song());
    scroll_position = view.verticalScrollBar()->value();
    playlist.removeRows(100, 10);
    QCoreApplication::processEvents();
    ASSERT_LT(view.verticalScrollBar()->value(), scroll_position);
    ASSERT_FALSE(row_is_shown(51));
    playlist.set_current_row(51, Playlist::AutoScroll::Maybe);
    EXPECT_TRUE(row_is_shown(51));
  }

  // The playlist is still not scrolled to the next song just after the user scrolled, also when the view was enlarged.
  view.resize(300, 300);
  QCoreApplication::processEvents();
  view.verticalScrollBar()->setValue(view.verticalScrollBar()->maximum());
  view.resize(300, 600);
  QCoreApplication::processEvents();
  playlist.set_current_row(52, Playlist::AutoScroll::Maybe);
  EXPECT_FALSE(row_is_shown(52));

}

// Regression test: when the song which is the current index was removed, the view scrolled to the song next to it, and it was handled as a scroll by the user, so the playlist didn't follow the playing song afterwards.
TEST_F(PlaylistViewTest, PlayingSongIsFollowedAfterRemovingCurrentIndex) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  for (int i = 0; i < 200; ++i) songs << MakeSong(QString::number(i));
  playlist.InsertSongs(songs);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  const auto row_is_shown = [&view](const int row) { return view.viewport()->rect().intersects(view.visualRect(view.model()->index(row, static_cast<int>(Playlist::Column::Title)))); };
  // Selects a song without scrolling to it, the view shows the playing song.
  const auto select_row = [&playlist, &view, &row_is_shown](const int row) {
    view.setAutoScroll(false);
    view.selectionModel()->setCurrentIndex(view.model()->index(row, static_cast<int>(Playlist::Column::Title)), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    view.setAutoScroll(true);
    playlist.set_current_row(150, Playlist::AutoScroll::Always);
    return row_is_shown(150) && !row_is_shown(row);
  };

  for (const QAbstractItemView::ScrollMode scroll_mode : {QAbstractItemView::ScrollPerItem, QAbstractItemView::ScrollPerPixel}) {
    view.setVerticalScrollMode(scroll_mode);
    QCoreApplication::processEvents();

    // A song next to the removed song becomes the current index, which one depends on the row and the selection mode, the playlist uses extended selection.
    for (const std::pair<int, QAbstractItemView::SelectionMode> &test : {std::make_pair(10, QAbstractItemView::ExtendedSelection), std::make_pair(0, QAbstractItemView::ExtendedSelection), std::make_pair(10, QAbstractItemView::SingleSelection)}) {
      const int row = test.first;
      SCOPED_TRACE(testing::Message() << "row " << row << " selection mode " << static_cast<int>(test.second));
      view.setSelectionMode(test.second);
      ASSERT_TRUE(select_row(row));
      const int scroll_position = view.verticalScrollBar()->value();
      playlist.removeRows(row, 1);
      QCoreApplication::processEvents();
      ASSERT_TRUE(view.currentIndex().isValid());
      EXPECT_FALSE(row_is_shown(view.currentIndex().row()));
      EXPECT_EQ(scroll_position, view.verticalScrollBar()->value());
      EXPECT_TRUE(view.hasAutoScroll());
      ASSERT_FALSE(row_is_shown(50));
      playlist.set_current_row(50, Playlist::AutoScroll::Maybe);
      EXPECT_TRUE(row_is_shown(50));
    }

    // When the user removes the selected song, the view shows the song which is selected instead, and still follows the playing song.
    view.setSelectionMode(QAbstractItemView::ExtendedSelection);
    ASSERT_TRUE(select_row(10));
    view.RemoveSelected();
    QCoreApplication::processEvents();
    ASSERT_EQ(10, view.currentIndex().row());
    EXPECT_TRUE(row_is_shown(10));
    ASSERT_FALSE(row_is_shown(50));
    playlist.set_current_row(50, Playlist::AutoScroll::Maybe);
    EXPECT_TRUE(row_is_shown(50));
  }

  // The playlist is still not scrolled to the next song just after the user scrolled.
  ASSERT_TRUE(select_row(10));
  view.verticalScrollBar()->setValue(view.verticalScrollBar()->maximum());
  playlist.removeRows(10, 1);
  QCoreApplication::processEvents();
  playlist.set_current_row(50, Playlist::AutoScroll::Maybe);
  EXPECT_FALSE(row_is_shown(50));

}

// Regression test: adding songs at the end of the playlist also scrolled sideways to the title, and didn't scroll to the songs when the title was hidden and the view scrolls per pixel.
TEST_F(PlaylistViewTest, AddingSongsDoesNotScrollSideways) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  for (int i = 0; i < 200; ++i) songs << MakeSong(QString::number(i));
  playlist.InsertSongs(songs);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  const auto row_is_at_top = [&view](const int row) {
    const QRect rect = view.visualRect(view.model()->index(row, static_cast<int>(Playlist::Column::Artist)));
    return rect.height() > 0 && rect.top() == 0;
  };

  // The columns are wider than the view, and the title is scrolled out of view.
  PlaylistHeader *header = qobject_cast<PlaylistHeader*>(view.header());
  ASSERT_TRUE(header);
  header->SetStretchEnabled(false);
  constexpr int kTitleColumn = static_cast<int>(Playlist::Column::Title);
  header->resizeSection(static_cast<int>(Playlist::Column::Album), view.viewport()->width() * 2);
  const int horizontal_position = view.horizontalScrollBar()->maximum();
  view.horizontalScrollBar()->setValue(horizontal_position);
  ASSERT_GT(horizontal_position, 0);
  ASSERT_FALSE(view.visualRect(view.model()->index(0, kTitleColumn)).intersects(view.viewport()->rect()));

  playlist.InsertSongs(songs);
  EXPECT_TRUE(row_is_at_top(200));
  EXPECT_EQ(horizontal_position, view.horizontalScrollBar()->value());

  // The title is hidden.
  view.setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
  header->HideSection(kTitleColumn);
  ASSERT_TRUE(header->isSectionHidden(kTitleColumn));
  const int horizontal_position_title_hidden = view.horizontalScrollBar()->value();
  playlist.InsertSongs(songs);
  EXPECT_TRUE(row_is_at_top(400));
  EXPECT_EQ(horizontal_position_title_hidden, view.horizontalScrollBar()->value());

}

// Regression test: jumping to the playing or last played song also scrolled sideways to the title, and also when the row was already shown, if the title was scrolled out of view or hidden.
TEST_F(PlaylistViewTest, JumpingToSongDoesNotScrollSideways) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  Playlist other_playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 2);
  SongList songs;
  for (int i = 0; i < 200; ++i) songs << MakeSong(QString::number(i));
  playlist.InsertSongs(songs);
  other_playlist.InsertSongs(songs);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  const auto row_is_shown = [&view](const int row) {
    const QRect rect = view.visualRect(view.model()->index(row, static_cast<int>(Playlist::Column::Artist)));
    return rect.height() > 0 && rect.top() >= 0 && rect.bottom() < view.viewport()->height();
  };

  // The columns are wider than the view, and the title is scrolled out of view.
  PlaylistHeader *header = qobject_cast<PlaylistHeader*>(view.header());
  ASSERT_TRUE(header);
  header->SetStretchEnabled(false);
  constexpr int kTitleColumn = static_cast<int>(Playlist::Column::Title);
  header->resizeSection(static_cast<int>(Playlist::Column::Album), view.viewport()->width() * 2);
  const int horizontal_position = view.horizontalScrollBar()->maximum();
  view.horizontalScrollBar()->setValue(horizontal_position);
  ASSERT_GT(horizontal_position, 0);
  ASSERT_FALSE(view.visualRect(view.model()->index(0, kTitleColumn)).intersects(view.viewport()->rect()));
  ASSERT_TRUE(row_is_shown(3));

  // The row is already shown.
  playlist.set_current_row(3, Playlist::AutoScroll::Never);
  view.JumpToCurrentlyPlayingTrack();
  EXPECT_EQ(0, view.verticalScrollBar()->value());
  EXPECT_EQ(horizontal_position, view.horizontalScrollBar()->value());

  // The row is not shown.
  playlist.set_current_row(100, Playlist::AutoScroll::Never);
  view.JumpToCurrentlyPlayingTrack();
  EXPECT_TRUE(row_is_shown(100));
  EXPECT_EQ(horizontal_position, view.horizontalScrollBar()->value());

  // The last played song of the other playlist is shown when switching to it.
  other_playlist.set_current_row(150, Playlist::AutoScroll::Never);
  other_playlist.set_current_row(-1);
  ASSERT_EQ(150, other_playlist.last_played_row());
  view.setModel(other_playlist.filter());
  view.SetPlaylist(&other_playlist);
  EXPECT_EQ(150, view.currentIndex().row());
  EXPECT_TRUE(row_is_shown(150));
  EXPECT_EQ(horizontal_position, view.horizontalScrollBar()->value());

  // The title is hidden, the rows are scrolled by row or by pixel.
  header->HideSection(kTitleColumn);
  for (const QAbstractItemView::ScrollMode scroll_mode : {QAbstractItemView::ScrollPerItem, QAbstractItemView::ScrollPerPixel}) {
    view.setVerticalScrollMode(scroll_mode);
    view.scrollToTop();
    other_playlist.set_current_row(2, Playlist::AutoScroll::Never);
    view.JumpToCurrentlyPlayingTrack();
    EXPECT_EQ(0, view.verticalScrollBar()->value());
    other_playlist.set_current_row(100, Playlist::AutoScroll::Never);
    view.JumpToCurrentlyPlayingTrack();
    EXPECT_TRUE(row_is_shown(100));
    const int vertical_position = view.verticalScrollBar()->value();
    other_playlist.set_current_row(101, Playlist::AutoScroll::Never);
    ASSERT_TRUE(row_is_shown(101));
    view.JumpToCurrentlyPlayingTrack();
    EXPECT_EQ(vertical_position, view.verticalScrollBar()->value());
  }

}

namespace {

// Collects the region painted in a widget.
class PaintedRegion : public QObject {
 public:
  bool eventFilter(QObject *object, QEvent *event) override {
    if (event->type() == QEvent::Paint) region += static_cast<QPaintEvent*>(event)->region();
    return QObject::eventFilter(object, event);
  }

  QRegion region;
};

}  // namespace

// Regression test: the rows were not repainted when the alignment of a column was changed, and the playing row was still drawn with the old alignment, since it's cached.
TEST_F(PlaylistViewTest, ColumnAlignmentChangeRepaintsRows) {

  {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kShowBars, true);
    s.setValue(PlaylistSettings::kGlowEffect, false);
    s.endGroup();
  }

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeSong(u"First"_s) << MakeSong(u"Second"_s));
  playlist.set_current_row(0);
  PlaylistView view;
  // PlaylistManager connects this for each playlist.
  QObject::connect(&view, &PlaylistView::ColumnAlignmentChanged, &playlist, &Playlist::SetColumnAlignment);
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  const int title_column = static_cast<int>(Playlist::Column::Title);
  for (int column = 0; column < view.header()->count(); ++column) {
    view.header()->setSectionHidden(column, column != title_column);
  }
  view.setFocusPolicy(Qt::NoFocus);
  view.selectionModel()->clear();

  const auto row_rect = [&view](const int row) { return view.visualRect(view.model()->index(row, title_column)); };
  const auto row_image = [&view, row_rect](const int row) { return view.viewport()->grab(row_rect(row)).toImage(); };
  // Grabbing only a row doesn't update the cached row, so paint everything first.
  const auto paint_all = [&view]() { return view.viewport()->grab(); };

  paint_all();
  const QImage playing_row_image = row_image(0);
  const QImage other_row_image = row_image(1);
  ASSERT_EQ(playing_row_image, row_image(0));
  ASSERT_EQ(other_row_image, row_image(1));

  // Let pending paints finish, nothing is painted without a change.
  PaintedRegion painted;
  view.viewport()->installEventFilter(&painted);
  ASSERT_TRUE(QTest::qWaitFor([&painted]() {
    painted.region = QRegion();
    QCoreApplication::processEvents();
    return painted.region.isEmpty();
  }, 2000));

  view.SetColumnAlignment(title_column, Qt::AlignRight | Qt::AlignVCenter);
  EXPECT_TRUE(QTest::qWaitFor([&painted, row_rect]() { return painted.region.contains(row_rect(0).center()) && painted.region.contains(row_rect(1).center()); }, 2000));

  paint_all();
  EXPECT_NE(other_row_image, row_image(1));
  EXPECT_NE(playing_row_image, row_image(0));

}

// Regression test: when the glow effect was disabled in the settings while playing, and then enabled again, the playing row didn't glow until the playback was started again.
TEST_F(PlaylistViewTest, GlowStartsAgainWhenEnabled) {

  const auto set_glow_enabled = [](const bool enabled) {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kShowBars, true);
    s.setValue(PlaylistSettings::kGlowEffect, enabled);
    s.endGroup();
  };

  set_glow_enabled(true);
  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeSong(u"Album"_s));
  playlist.set_current_row(0);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  PaintedRegion painted;
  view.viewport()->installEventFilter(&painted);
  // The playing row is painted for each step of the glow, about 60 ms apart.
  const auto is_glowing = [&view, &painted]() {
    // Paints from the changes before are not from the glow.
    QTest::qWait(100);
    painted.region = QRegion();
    const QPoint position = view.visualRect(view.model()->index(0, 0)).center();
    return QTest::qWaitFor([&painted, position]() { return painted.region.contains(position); }, 400);
  };

  EXPECT_FALSE(is_glowing());
  ASSERT_TRUE(QMetaObject::invokeMethod(&view, "StartGlowing", Qt::DirectConnection));
  EXPECT_TRUE(is_glowing());

  set_glow_enabled(false);
  view.ReloadSettings();
  EXPECT_FALSE(is_glowing());

  set_glow_enabled(true);
  view.ReloadSettings();
  EXPECT_TRUE(is_glowing());

  // Paused while the glow is disabled.
  set_glow_enabled(false);
  view.ReloadSettings();
  ASSERT_TRUE(QMetaObject::invokeMethod(&view, "StopGlowing", Qt::DirectConnection));
  set_glow_enabled(true);
  view.ReloadSettings();
  EXPECT_FALSE(is_glowing());

}

// Regression test: when a restore finished, the last played song was selected, which replaced a selection made while the playlist was restored.
TEST_F(PlaylistViewTest, SelectionMadeWhileRestoringIsKept) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeSong(u"One"_s) << MakeSong(u"Two"_s) << MakeSong(u"Three"_s));
  playlist.set_current_row(2);
  ASSERT_EQ(2, playlist.last_played_row());
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  view.setSelectionMode(QAbstractItemView::ExtendedSelection);

  // A song is selected while the playlist is restored.
  view.setCurrentIndex(view.model()->index(0, 0));
  ASSERT_TRUE(view.selectionModel()->isRowSelected(0, QModelIndex()));
  Q_EMIT playlist.RestoreFinished();
  EXPECT_EQ(0, view.currentIndex().row());
  EXPECT_TRUE(view.selectionModel()->isRowSelected(0, QModelIndex()));
  EXPECT_FALSE(view.selectionModel()->isRowSelected(2, QModelIndex()));

  // Without a selection, the last played song is selected.
  view.clearSelection();
  Q_EMIT playlist.RestoreFinished();
  EXPECT_EQ(2, view.currentIndex().row());
  EXPECT_TRUE(view.selectionModel()->isRowSelected(2, QModelIndex()));

}

// Regression test: clicking the rating of a selected song with Ctrl or Shift to change the selection also rated all the selected songs.
TEST_F(PlaylistViewTest, ClickingRatingWithCtrlOrShiftDoesNotRateSongs) {

  SharedPtr<MemoryDatabase> database = std::make_shared<MemoryDatabase>(nullptr);
  SharedPtr<CollectionBackend> collection_backend = std::make_shared<CollectionBackend>();
  collection_backend->Init(database, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  collection_backend->AddDirectory(u"/music"_s);
  const CollectionDirectoryList directories = collection_backend->GetAllDirectories();
  ASSERT_EQ(1, directories.count());
  SongList songs;
  for (const QString &title : {u"One"_s, u"Two"_s, u"Three"_s, u"Four"_s}) {
    Song song;
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_directory_id(directories.constFirst().id);
    song.set_url(QUrl::fromLocalFile(u"/music/"_s + title + u".flac"_s));
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    songs << song;
  }
  collection_backend->AddOrUpdateSongs(songs);
  PlaylistItemPtrList items;
  QList<int> ids;
  for (const Song &song : std::as_const(songs)) {
    const SongList collection_songs = collection_backend->GetSongsByUrl(song.url());
    ASSERT_EQ(1, collection_songs.count());
    Song collection_song = collection_songs.constFirst();
    collection_song.set_source(Song::Source::Collection);
    ids << collection_song.id();
    items << std::make_shared<CollectionPlaylistItem>(collection_song);
  }

  Playlist playlist(nullptr, nullptr, nullptr, collection_backend, nullptr, 1);
  playlist.InsertItems(items);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  const int rating_column = static_cast<int>(Playlist::Column::Rating);
  view.header()->setSectionHidden(rating_column, false);
  view.header()->resizeSection(rating_column, 100);
  // Like in the playlist container.
  view.setSelectionMode(QAbstractItemView::ExtendedSelection);
  const QModelIndex rating_index = view.model()->index(0, rating_column);
  ASSERT_TRUE(rating_index.data(Playlist::Role_CanSetRating).toBool());

  // The mouse is not moved, since the rating delegate is only created by Init().
  const auto click_last_star = [&view, &rating_index](const Qt::KeyboardModifiers modifiers) {
    view.selectAll();
    // Right of the stars is the highest rating.
    const QRect rect = view.visualRect(rating_index);
    const QPointF pos(rect.right() - 1, rect.center().y());
    QMouseEvent press_event(QEvent::MouseButtonPress, pos, view.viewport()->mapToGlobal(pos), Qt::LeftButton, Qt::LeftButton, modifiers);
    QCoreApplication::sendEvent(view.viewport(), &press_event);
    QMouseEvent release_event(QEvent::MouseButtonRelease, pos, view.viewport()->mapToGlobal(pos), Qt::LeftButton, Qt::NoButton, modifiers);
    QCoreApplication::sendEvent(view.viewport(), &release_event);
    // The ratings are updated from the event loop.
    QTest::qWait(100);
  };
  const auto ratings = [&collection_backend, &ids]() {
    QList<float> ret;
    for (const int id : std::as_const(ids)) ret << collection_backend->GetSongById(id).rating();
    return ret;
  };
  const QList<float> unrated = ratings();
  ASSERT_FALSE(view.visualRect(rating_index).isEmpty());

  for (const Qt::KeyboardModifiers modifiers : {Qt::KeyboardModifiers(Qt::ControlModifier), Qt::KeyboardModifiers(Qt::ShiftModifier)}) {
    SCOPED_TRACE(static_cast<int>(modifiers));
    click_last_star(modifiers);
    EXPECT_EQ(unrated, ratings());
  }

  // A click without them rates the selected songs.
  click_last_star(Qt::NoModifier);
  EXPECT_EQ(QList<float>({1.0F, 1.0F, 1.0F, 1.0F}), ratings());

  // Only the selected songs are rated, also when the selection has more than one range.
  // Left of the stars is no rating.
  const auto click_no_stars = [&view](const QModelIndex &idx) {
    const QRect rect = view.visualRect(idx);
    const QPointF pos(rect.left() + 1, rect.center().y());
    QMouseEvent press_event(QEvent::MouseButtonPress, pos, view.viewport()->mapToGlobal(pos), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &press_event);
    QMouseEvent release_event(QEvent::MouseButtonRelease, pos, view.viewport()->mapToGlobal(pos), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &release_event);
    QTest::qWait(100);
  };
  view.clearSelection();
  view.selectionModel()->select(view.model()->index(0, 0), QItemSelectionModel::Select | QItemSelectionModel::Rows);
  view.selectionModel()->select(view.model()->index(2, 0), QItemSelectionModel::Select | QItemSelectionModel::Rows);
  ASSERT_EQ(2, view.selectionModel()->selection().count());
  click_no_stars(view.model()->index(2, rating_column));
  EXPECT_EQ(QList<float>({0.0F, 1.0F, 0.0F, 1.0F}), ratings());

  // Clicking a song which is not selected only rates that song.
  view.clearSelection();
  view.selectionModel()->select(view.model()->index(0, 0), QItemSelectionModel::Select | QItemSelectionModel::Rows);
  click_no_stars(view.model()->index(1, rating_column));
  EXPECT_EQ(QList<float>({0.0F, 0.0F, 0.0F, 1.0F}), ratings());

}

// Regression test: while Ctrl or Shift was held, hovering the rating still showed the new rating on the selected songs, but clicking with them doesn't set the rating.
TEST_F(PlaylistViewTest, RatingIsNotShownWhileCtrlOrShiftIsHeld) {

  // The rating can only be set for songs in the collection.
  PlaylistItemPtrList items;
  int id = 0;
  for (const QString &album : {u"One"_s, u"Two"_s}) {
    Song song = MakeSong(album);
    song.set_source(Song::Source::Collection);
    song.set_id(++id);
    items << std::make_shared<CollectionPlaylistItem>(song);
  }
  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertItems(items);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  view.SetItemDelegates();
  const int rating_column = static_cast<int>(Playlist::Column::Rating);
  view.header()->setSectionHidden(rating_column, false);
  view.header()->resizeSection(rating_column, 100);
  RatingItemDelegate *rating_delegate = qobject_cast<RatingItemDelegate*>(view.itemDelegateForColumn(rating_column));
  ASSERT_TRUE(rating_delegate);
  const QModelIndex rating_index = view.model()->index(0, rating_column);
  ASSERT_TRUE(rating_index.data(Playlist::Role_CanSetRating).toBool());
  const QRect rect = view.visualRect(rating_index);
  ASSERT_FALSE(rect.isEmpty());

  const auto move_mouse = [&view, &rect](const Qt::KeyboardModifiers modifiers) {
    const QPointF pos(rect.center());
    QMouseEvent event(QEvent::MouseMove, pos, view.viewport()->mapToGlobal(pos), Qt::NoButton, Qt::NoButton, modifiers);
    QCoreApplication::sendEvent(view.viewport(), &event);
  };

  for (const Qt::KeyboardModifiers modifiers : {Qt::KeyboardModifiers(Qt::ControlModifier), Qt::KeyboardModifiers(Qt::ShiftModifier)}) {
    SCOPED_TRACE(static_cast<int>(modifiers));
    move_mouse(modifiers);
    EXPECT_FALSE(rating_delegate->is_mouse_over());
  }

  move_mouse(Qt::NoModifier);
  EXPECT_TRUE(rating_delegate->is_mouse_over());

  // Pressing Ctrl or Shift while hovering the rating also stops showing it.
  for (const Qt::Key key : {Qt::Key_Control, Qt::Key_Shift}) {
    SCOPED_TRACE(static_cast<int>(key));
    move_mouse(Qt::NoModifier);
    ASSERT_TRUE(rating_delegate->is_mouse_over());
    QKeyEvent key_event(QEvent::KeyPress, key, key == Qt::Key_Control ? Qt::ControlModifier : Qt::ShiftModifier);
    QCoreApplication::sendEvent(&view, &key_event);
    EXPECT_FALSE(rating_delegate->is_mouse_over());
  }

  // Ctrl or Shift can be pressed while another widget has the keyboard focus, then clicking with them stops showing the rating, and doesn't set it.
  const float rating = playlist.item_at(0)->EffectiveMetadata().rating();
  for (const Qt::KeyboardModifiers modifiers : {Qt::KeyboardModifiers(Qt::ControlModifier), Qt::KeyboardModifiers(Qt::ShiftModifier)}) {
    SCOPED_TRACE(static_cast<int>(modifiers));
    move_mouse(Qt::NoModifier);
    ASSERT_TRUE(rating_delegate->is_mouse_over());
    const QPointF pos(rect.center());
    QMouseEvent press_event(QEvent::MouseButtonPress, pos, view.viewport()->mapToGlobal(pos), Qt::LeftButton, Qt::LeftButton, modifiers);
    QCoreApplication::sendEvent(view.viewport(), &press_event);
    QMouseEvent release_event(QEvent::MouseButtonRelease, pos, view.viewport()->mapToGlobal(pos), Qt::LeftButton, Qt::NoButton, modifiers);
    QCoreApplication::sendEvent(view.viewport(), &release_event);
    EXPECT_FALSE(rating_delegate->is_mouse_over());
    EXPECT_FLOAT_EQ(rating, playlist.item_at(0)->EffectiveMetadata().rating());
  }

}

// Regression test: the context menu opened with the keyboard was shown at the current index, which has no rectangle when its column is hidden, so the menu was shown at the top left of the playlist.
TEST_F(PlaylistViewTest, KeyboardContextMenuIsShownAtRowWhenColumnIsHidden) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  for (int i = 0; i < 40; ++i) songs << MakeSong(QString::number(i));
  playlist.InsertSongs(songs);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  const int hidden_column = view.header()->logicalIndex(1);
  const int shown_column = view.header()->logicalIndex(0);
  view.setCurrentIndex(view.model()->index(3, hidden_column));
  view.header()->setSectionHidden(hidden_column, true);
  ASSERT_EQ(3, view.currentIndex().row());
  ASSERT_EQ(hidden_column, view.currentIndex().column());

  QSignalSpy spy(&view, &PlaylistView::ShowPlaylistContextMenu);
  const QPoint event_pos(5, 5);
  const auto open_menu = [&view, &spy, &event_pos]() {
    spy.clear();
    // The constructor with the reason is deprecated since Qt 6.13, where the reason is taken from the device.
#if QT_VERSION >= QT_VERSION_CHECK(6, 13, 0)
    QContextMenuEvent event(event_pos, view.viewport()->mapToGlobal(event_pos), Qt::NoModifier, QInputDevice::primaryKeyboard());
#else
    QContextMenuEvent event(QContextMenuEvent::Keyboard, event_pos, view.viewport()->mapToGlobal(event_pos));
#endif
    QCoreApplication::sendEvent(view.viewport(), &event);
    return spy.count() == 1 ? view.viewport()->mapFromGlobal(spy.constFirst().constFirst().toPoint()) : QPoint(-1, -1);
  };

  const QRect row_rect = view.visualRect(view.model()->index(3, shown_column));
  ASSERT_TRUE(row_rect.isValid());
  QPoint pos = open_menu();
  EXPECT_GE(pos.y(), row_rect.top());
  EXPECT_LE(pos.y(), row_rect.bottom());

  // The first shown column has no width.
  const int shown_width = view.header()->sectionSize(shown_column);
  view.header()->resizeSection(shown_column, 0);
  pos = open_menu();
  EXPECT_TRUE(view.viewport()->rect().contains(pos));
  EXPECT_GE(pos.y(), row_rect.top());
  EXPECT_LE(pos.y(), row_rect.bottom());
  view.header()->resizeSection(shown_column, shown_width);

  // The first shown column is scrolled out of view.
  view.header()->resizeSection(view.header()->logicalIndex(2), view.viewport()->width() * 3);
  view.horizontalScrollBar()->setValue(view.horizontalScrollBar()->maximum());
  ASSERT_FALSE(view.visualRect(view.model()->index(3, shown_column)).intersects(view.viewport()->rect()));
  pos = open_menu();
  EXPECT_TRUE(view.viewport()->rect().contains(pos));
  EXPECT_GE(pos.y(), row_rect.top());
  EXPECT_LE(pos.y(), row_rect.bottom());

  // When the row is scrolled out of view, the menu is shown at the nearest position in the view.
  view.scrollToBottom();
  ASSERT_FALSE(view.visualRect(view.model()->index(3, shown_column)).intersects(view.viewport()->rect()));
  pos = open_menu();
  EXPECT_TRUE(view.viewport()->rect().contains(pos));
  EXPECT_EQ(0, pos.y());

}

// Regression test: typing in the playlist was always sent to the filter, which is not shown when the toolbar is hidden, so typing didn't jump to a matching song either.
TEST_F(PlaylistViewTest, TypingJumpsToSongWhenFilterIsHidden) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  for (const QString &title : {u"Apple"_s, u"Banana"_s, u"Cherry"_s}) {
    Song song(Song::Source::Stream);
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl(u"https://example.com/"_s + title));
    songs << song;
  }
  playlist.InsertSongs(songs);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  const int title_column = static_cast<int>(Playlist::Column::Title);
  QSignalSpy spy(&view, &PlaylistView::FocusOnFilterSignal);

  // The text is typed in the filter when it's shown.
  view.setCurrentIndex(view.model()->index(0, title_column));
  QTest::keyClick(&view, Qt::Key_C);
  EXPECT_EQ(1, spy.count());
  EXPECT_EQ(0, view.currentIndex().row());

  view.set_filter_shown(false);
  QTest::keyClick(&view, Qt::Key_C);
  EXPECT_EQ(1, spy.count());
  EXPECT_EQ(2, view.currentIndex().row());

}

// Regression test: only keys from ! to Z without modifiers were typed in the filter, so capital letters, letters which are not in A to Z, and digits from the keypad jumped to a song instead, and were not in the filter.
TEST_F(PlaylistViewTest, TypedTextIsSentToFilter) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  for (const QString &title : {u"Apple"_s, u"Banana"_s}) {
    Song song(Song::Source::Stream);
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl(u"https://example.com/"_s + title));
    songs << song;
  }
  playlist.InsertSongs(songs);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  const int title_column = static_cast<int>(Playlist::Column::Title);
  view.setCurrentIndex(view.model()->index(1, title_column));
  QSignalSpy spy(&view, &PlaylistView::FocusOnFilterSignal);

  const auto press_key = [&view](const int key, const Qt::KeyboardModifiers modifiers, const QString &text) {
    QKeyEvent event(QEvent::KeyPress, key, modifiers, text);
    QCoreApplication::sendEvent(&view, &event);
  };

  press_key(Qt::Key_A, Qt::ShiftModifier, u"A"_s);
  press_key(Qt::Key_Adiaeresis, Qt::NoModifier, u"ä"_s);
  press_key(Qt::Key_5, Qt::KeypadModifier, u"5"_s);
  press_key(Qt::Key_ParenLeft, Qt::ShiftModifier, u"("_s);
  EXPECT_EQ(4, spy.count());
  // The current song is not changed by searching for it.
  EXPECT_EQ(1, view.currentIndex().row());

  // Shortcuts and keys without text are not typed in the filter.
  press_key(Qt::Key_A, Qt::ControlModifier, u"\u0001"_s);
#ifndef Q_OS_MACOS
  press_key(Qt::Key_A, Qt::AltModifier, u"a"_s);
#endif
  press_key(Qt::Key_Tab, Qt::NoModifier, u"\t"_s);
  press_key(Qt::Key_Shift, Qt::ShiftModifier, QString());
  EXPECT_EQ(4, spy.count());

}

// Regression test: characters typed with AltGr on Windows, which is reported as Ctrl and Alt, or with Option on macOS, which is reported as Alt, and characters which are two UTF-16 code units, were not typed in the filter.
TEST_F(PlaylistViewTest, TextTypedWithAltGrIsSentToFilter) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  QStringList typed;
  QObject::connect(&view, &PlaylistView::FocusOnFilterSignal, &view, [&typed](QKeyEvent *event) { typed << event->text(); });

  const auto press_key = [&view](const int key, const Qt::KeyboardModifiers modifiers, const QString &text) {
    QKeyEvent event(QEvent::KeyPress, key, modifiers, text);
    QCoreApplication::sendEvent(&view, &event);
  };

#ifdef Q_OS_MACOS
  const Qt::KeyboardModifiers altgr = Qt::AltModifier;
#else
  const Qt::KeyboardModifiers altgr = Qt::ControlModifier | Qt::AltModifier;
#endif
  const QString emoji = QString::fromUtf8("\xF0\x9F\x8E\xB5");
  press_key(Qt::Key_A, altgr, u"ą"_s);
  press_key(Qt::Key_A, altgr | Qt::ShiftModifier, u"Ą"_s);
  press_key(Qt::Key_At, altgr, u"@"_s);
  press_key(Qt::Key_unknown, Qt::NoModifier, emoji);
  const QStringList expected = QStringList() << u"ą"_s << u"Ą"_s << u"@"_s << emoji;
  EXPECT_EQ(expected, typed);

  // Shortcuts, and half a character, are not typed in the filter.
  press_key(Qt::Key_A, altgr, u"\u0001"_s);
  press_key(Qt::Key_1, Qt::ControlModifier, u"1"_s);
  press_key(Qt::Key_1, Qt::ControlModifier | Qt::ShiftModifier, u"1"_s);
  press_key(Qt::Key_1, Qt::MetaModifier, u"1"_s);
  press_key(Qt::Key_1, altgr | Qt::MetaModifier, u"1"_s);
  press_key(Qt::Key_unknown, Qt::NoModifier, emoji.left(1));
  EXPECT_EQ(expected, typed);

}

namespace {

// Starts a drag like the view does when the mouse is moved with the button pressed.
class DragStartingPlaylistView : public PlaylistView {
 public:
  void StartDrag() { startDrag(Qt::CopyAction | Qt::MoveAction); }
};

}  // namespace

// Regression test: a drag was started also when nothing was selected, like when the pressed row was removed before the drag started, the drag had no data, and was not deleted until the view was deleted.
TEST_F(PlaylistViewTest, DragWithoutSelectionIsNotStarted) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeSong(u"A"_s));
  DragStartingPlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  view.clearSelection();
  ASSERT_TRUE(view.selectionModel()->selectedIndexes().isEmpty());

  view.StartDrag();
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  EXPECT_TRUE(view.findChildren<QDrag*>().isEmpty());

}

// Regression test: the glow repainted the rectangle where the playing row was painted last, after a small scroll the rows are moved without painting them, so the glow was painted where the row was before.
TEST_F(PlaylistViewTest, GlowFollowsPlayingRowAfterScrolling) {

  {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kShowBars, true);
    s.setValue(PlaylistSettings::kGlowEffect, true);
    s.endGroup();
    // Without a background image, the rows are moved without painting them when scrolling.
    s.beginGroup(AppearanceSettings::kSettingsGroup);
    s.setValue(AppearanceSettings::kBackgroundImageType, static_cast<int>(AppearanceSettings::BackgroundImageType::None));
    s.endGroup();
  }
  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  for (int i = 0; i < 40; ++i) songs << MakeSong(QString::number(i));
  playlist.InsertSongs(songs);
  playlist.set_current_row(10);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  view.scrollToTop();
  ASSERT_TRUE(QMetaObject::invokeMethod(&view, "StartGlowing", Qt::DirectConnection));
  QTest::qWait(200);

  // Scroll the playing row up by two rows.
  const int row_height = view.visualRect(view.model()->index(0, 0)).height();
  ASSERT_GT(row_height, 0);
  view.verticalScrollBar()->setValue(view.verticalScrollMode() == QAbstractItemView::ScrollPerItem ? 2 : 2 * row_height);
  QTest::qWait(100);

  PaintedRegion painted;
  view.viewport()->installEventFilter(&painted);
  const QPoint position = view.visualRect(view.model()->index(10, 0)).center();
  ASSERT_TRUE(view.viewport()->rect().contains(position));
  EXPECT_TRUE(QTest::qWaitFor([&painted, position]() { return painted.region.contains(position); }, 1000));

}

// Regression test: when the background was changed to the album cover in the settings while playing a song without a cover, the default cover was used as the background.
TEST_F(PlaylistViewTest, DefaultCoverIsNotUsedAsBackground) {

  const auto set_background_type = [](PlaylistView *view, const AppearanceSettings::BackgroundImageType background_image_type) {
    Settings s;
    s.beginGroup(AppearanceSettings::kSettingsGroup);
    s.setValue(AppearanceSettings::kBackgroundImageType, static_cast<int>(background_image_type));
    s.endGroup();
    view->ReloadSettings();
  };

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  // The image is the default cover when the song has no cover, or when the cover is unset.
  for (const AlbumCoverLoaderResult::Type type : {AlbumCoverLoaderResult::Type::None, AlbumCoverLoaderResult::Type::Unset}) {
    SCOPED_TRACE(static_cast<int>(type));

    set_background_type(&view, AppearanceSettings::BackgroundImageType::None);
    Play(&view, MakeSong(u"No cover"_s), Qt::red, type);
    set_background_type(&view, AppearanceSettings::BackgroundImageType::Album);
    ASSERT_TRUE(WaitForFade(&view));
    EXPECT_FALSE(IsRed(BackgroundColor(&view))) << BackgroundColor(&view).name().toStdString();

    // A cover is used as the background, also when it was loaded before the background was changed.
    set_background_type(&view, AppearanceSettings::BackgroundImageType::None);
    Play(&view, MakeSong(u"Cover"_s), Qt::green);
    set_background_type(&view, AppearanceSettings::BackgroundImageType::Album);
    ASSERT_TRUE(WaitForFade(&view));
    EXPECT_TRUE(IsGreen(BackgroundColor(&view))) << BackgroundColor(&view).name().toStdString();

    // The cover is removed from the background when the next song has no cover.
    Play(&view, MakeSong(u"No cover"_s), Qt::red, type);
    ASSERT_TRUE(WaitForFade(&view));
    EXPECT_FALSE(IsGreen(BackgroundColor(&view))) << BackgroundColor(&view).name().toStdString();
    EXPECT_FALSE(IsRed(BackgroundColor(&view))) << BackgroundColor(&view).name().toStdString();
  }

}

// Regression test: each time another playlist was shown, the selection models of the previous playlist were kept, and updated with every change to their playlist, until the playlist was closed.
TEST_F(PlaylistViewTest, SwitchingPlaylistDeletesOldSelectionModels) {

  Playlist first_playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  Playlist second_playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 2);
  for (Playlist *playlist : {&first_playlist, &second_playlist}) {
    playlist->InsertItems(PlaylistItemPtrList() << PlaylistItem::NewFromSong(MakeSong(u"A"_s)) << PlaylistItem::NewFromSong(MakeSong(u"B"_s)));
  }
  PlaylistView view;
  ShowView(&first_playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  for (int i = 0; i < 3; ++i) {
    for (Playlist *playlist : {&second_playlist, &first_playlist}) {
      view.setModel(playlist->filter());
      view.SetPlaylist(playlist);
      QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

      EXPECT_EQ(QList<QItemSelectionModel*>() << view.selectionModel(), view.findChildren<QItemSelectionModel*>());
      EXPECT_EQ(view.selectionModel(), view.header()->selectionModel());
      EXPECT_EQ(playlist->filter(), view.selectionModel()->model());

      // Setting the same model again keeps the selection model.
      view.setModel(playlist->filter());
      QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
      view.selectionModel()->select(playlist->filter()->index(1, 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
      ASSERT_EQ(1, view.selectionModel()->selectedRows().count());
      EXPECT_EQ(1, view.selectionModel()->selectedRows().constFirst().row());
    }
  }

}

// Regression test: after something which can't be dropped was dragged over the playlist, mouse moves were ignored with Qt before 6.7, which doesn't send a leave event then.
TEST_F(PlaylistViewTest, MouseMovesWorkAfterRejectedDrag) {

  // The rating delegate is only created by Init(), it's not used when the rating is locked.
  {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kRatingLocked, true);
    s.endGroup();
  }
  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeSong(u"A"_s) << MakeSong(u"B"_s));
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  view.setDragDropMode(QAbstractItemView::DragDrop);

  const auto position = [&view](const int row) { return view.visualRect(view.model()->index(row, 0)).center(); };
  const auto move_mouse = [&view, &position](const int row) {
    const QPointF pos = position(row);
    QMouseEvent event(QEvent::MouseMove, pos, view.viewport()->mapToGlobal(pos), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &event);
  };
  const auto drag_enter = [&view, &position](const QMimeData *mimedata) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    const QPointF pos = position(0);
#else
    const QPoint pos = position(0);
#endif
    QDragEnterEvent event(pos, Qt::CopyAction, mimedata, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &event);
    return event.isAccepted();
  };
  QSignalSpy spy_entered(&view, &QAbstractItemView::entered);

  move_mouse(0);
  ASSERT_EQ(1, spy_entered.count());

  // No leave event is sent after the rejected drag.
  QMimeData rejected_mimedata;
  rejected_mimedata.setData(u"application/x-unknown"_s, QByteArray("0"));
  ASSERT_FALSE(drag_enter(&rejected_mimedata));
  move_mouse(1);
  EXPECT_EQ(2, spy_entered.count());

  // Mouse moves are still ignored during a drag which can be dropped.
  QMimeData accepted_mimedata;
  accepted_mimedata.setUrls(QList<QUrl>() << QUrl(u"https://example.com/song"_s));
  spy_entered.clear();
  ASSERT_TRUE(drag_enter(&accepted_mimedata));
  move_mouse(0);
  move_mouse(0);
  EXPECT_EQ(0, spy_entered.count());
  QDragLeaveEvent drag_leave_event;
  QCoreApplication::sendEvent(view.viewport(), &drag_leave_event);
  move_mouse(0);
  EXPECT_EQ(1, spy_entered.count());

}

namespace {

// Counts the rows which are drawn.
class RowCountingPlaylistView : public PlaylistView {
 public:
  int drawn_rows() const { return drawn_rows_; }
  void reset_drawn_rows() { drawn_rows_ = 0; }

 protected:
  void drawRow(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &idx) const override {
    ++drawn_rows_;
    PlaylistView::drawRow(painter, option, idx);
  }

 private:
  mutable int drawn_rows_ = 0;
};

}  // namespace

// Regression test: while dragging, the rows were drawn from the cache, and then the base class drew all of them again each time the drop indicator moved.
TEST_F(PlaylistViewTest, DragOverPlaylistDrawsRowsFromCache) {

  // The rating delegate is only created by Init(), it's not used when the rating is locked.
  {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kRatingLocked, true);
    s.endGroup();
  }
  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeSong(u"A"_s) << MakeSong(u"B"_s));
  RowCountingPlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  view.setDragDropMode(QAbstractItemView::DragDrop);

  // Dragging below the last row shows the drop indicator below it.
  const QRect last_row_rect = view.visualRect(view.model()->index(1, 0));
  ASSERT_TRUE(last_row_rect.isValid());
  const int drop_pos = last_row_rect.bottom() + 1;
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
  const QPointF pos(view.viewport()->width() / 2, drop_pos + 50);
#else
  const QPoint pos(view.viewport()->width() / 2, drop_pos + 50);
#endif
  QMimeData mimedata;
  mimedata.setUrls(QList<QUrl>() << QUrl(u"https://example.com/song"_s));
  QDragEnterEvent drag_enter_event(pos, Qt::CopyAction, &mimedata, Qt::LeftButton, Qt::NoModifier);
  QCoreApplication::sendEvent(view.viewport(), &drag_enter_event);
  ASSERT_TRUE(drag_enter_event.isAccepted());
  QDragMoveEvent drag_move_event(pos, Qt::CopyAction, &mimedata, Qt::LeftButton, Qt::NoModifier);
  QCoreApplication::sendEvent(view.viewport(), &drag_move_event);

  // The first paint draws the rows in the cache, the next paint only draws the cache and the drop indicator.
  view.reset_drawn_rows();
  view.viewport()->repaint();
  EXPECT_EQ(2, view.drawn_rows());
  view.reset_drawn_rows();
  const QImage image = view.viewport()->grab().toImage();
  ASSERT_FALSE(image.isNull());
  EXPECT_EQ(0, view.drawn_rows());

  // The drop indicator is still drawn.
  const QColor line_color = QApplication::palette().color(QPalette::Highlight);
  const QColor color = image.pixelColor(image.width() / 2, static_cast<int>(drop_pos * image.devicePixelRatio()));
  EXPECT_LE(std::abs(line_color.red() - color.red()) + std::abs(line_color.green() - color.green()) + std::abs(line_color.blue() - color.blue()), 30) << color.name().toStdString();

  QDragLeaveEvent drag_leave_event;
  QCoreApplication::sendEvent(view.viewport(), &drag_leave_event);

}

// Regression test: after scrolling while dragging, only the rows shown by scrolling were painted, and the cache was drawn from that paint, so it only had those rows, and the other rows were not shown until the drag ended.
TEST_F(PlaylistViewTest, DragAfterScrollingDrawsAllRowsInCache) {

  {
    Settings s;
    // The rating delegate is only created by Init(), it's not used when the rating is locked.
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kRatingLocked, true);
    s.endGroup();
    // Without a background image, the rows are moved without painting them when scrolling.
    s.beginGroup(AppearanceSettings::kSettingsGroup);
    s.setValue(AppearanceSettings::kBackgroundImageType, static_cast<int>(AppearanceSettings::BackgroundImageType::None));
    s.endGroup();
  }
  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  for (int i = 0; i < 40; ++i) songs << MakeSong(QString::number(i));
  playlist.InsertSongs(songs);
  RowCountingPlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  view.setDragDropMode(QAbstractItemView::DragDrop);

#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
  const QPointF pos(view.viewport()->width() / 2, view.viewport()->height() / 2);
#else
  const QPoint pos(view.viewport()->width() / 2, view.viewport()->height() / 2);
#endif
  QMimeData mimedata;
  mimedata.setUrls(QList<QUrl>() << QUrl(u"https://example.com/song"_s));
  QDragEnterEvent drag_enter_event(pos, Qt::CopyAction, &mimedata, Qt::LeftButton, Qt::NoModifier);
  QCoreApplication::sendEvent(view.viewport(), &drag_enter_event);
  ASSERT_TRUE(drag_enter_event.isAccepted());
  QDragMoveEvent drag_move_event(pos, Qt::CopyAction, &mimedata, Qt::LeftButton, Qt::NoModifier);
  QCoreApplication::sendEvent(view.viewport(), &drag_move_event);
  view.viewport()->repaint();

  // Scroll down by two rows, then the rows which are shown are painted, and drawn in the cache again.
  const int row_height = view.visualRect(view.model()->index(0, 0)).height();
  ASSERT_GT(row_height, 0);
  view.reset_drawn_rows();
  view.verticalScrollBar()->setValue(view.verticalScrollMode() == QAbstractItemView::ScrollPerItem ? 2 : 2 * row_height);
  QTest::qWait(100);

  int shown_rows = 0;
  for (int row = 0; row < view.model()->rowCount(); ++row) {
    if (view.visualRect(view.model()->index(row, 0)).intersects(view.viewport()->rect())) ++shown_rows;
  }
  ASSERT_GT(shown_rows, 4);
  EXPECT_GE(view.drawn_rows(), shown_rows);

  QDragLeaveEvent drag_leave_event;
  QCoreApplication::sendEvent(view.viewport(), &drag_leave_event);

}

// Regression test: the y position of the drop indicator was taken from the column in the first position, a hidden column has no rectangle, so the drop indicator was always drawn at the top.
TEST_F(PlaylistViewTest, DropIndicatorIsDrawnAtRowWhenFirstColumnIsHidden) {

  // The rating delegate is only created by Init(), it's not used when the rating is locked.
  {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kRatingLocked, true);
    s.endGroup();
  }
  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeSong(u"A"_s) << MakeSong(u"B"_s) << MakeSong(u"C"_s));
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  view.setDragDropMode(QAbstractItemView::DragDrop);
  view.header()->setSectionHidden(view.header()->logicalIndex(0), true);
  const int shown_column = view.header()->logicalIndex(1);
  ASSERT_FALSE(view.header()->isSectionHidden(shown_column));

  QMimeData mimedata;
  mimedata.setUrls(QList<QUrl>() << QUrl(u"https://example.com/song"_s));
  const auto drag_to = [&view, &mimedata](const int y) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    const QPointF pos(view.viewport()->width() / 2, y);
#else
    const QPoint pos(view.viewport()->width() / 2, y);
#endif
    QDragMoveEvent drag_move_event(pos, Qt::CopyAction, &mimedata, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &drag_move_event);
    return view.viewport()->grab().toImage();
  };
  const QColor line_color = QApplication::palette().color(QPalette::Highlight);
  const auto is_line = [&line_color](const QImage &image, const int y) {
    const QColor color = image.pixelColor(image.width() / 2, static_cast<int>(y * image.devicePixelRatio()));
    return std::abs(line_color.red() - color.red()) + std::abs(line_color.green() - color.green()) + std::abs(line_color.blue() - color.blue()) <= 30;
  };

#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
  const QPointF enter_pos(view.viewport()->width() / 2, 1);
#else
  const QPoint enter_pos(view.viewport()->width() / 2, 1);
#endif
  QDragEnterEvent drag_enter_event(enter_pos, Qt::CopyAction, &mimedata, Qt::LeftButton, Qt::NoModifier);
  QCoreApplication::sendEvent(view.viewport(), &drag_enter_event);
  ASSERT_TRUE(drag_enter_event.isAccepted());

  // Above the second row.
  const QRect second_row_rect = view.visualRect(view.model()->index(1, shown_column));
  ASSERT_TRUE(second_row_rect.isValid());
  QImage image = drag_to(second_row_rect.top() + 1);
  EXPECT_TRUE(is_line(image, second_row_rect.top()));

  // Below the last row.
  const QRect last_row_rect = view.visualRect(view.model()->index(2, shown_column));
  ASSERT_TRUE(last_row_rect.isValid());
  image = drag_to(last_row_rect.bottom() + 50);
  EXPECT_TRUE(is_line(image, last_row_rect.bottom() + 1));

  QDragLeaveEvent drag_leave_event;
  QCoreApplication::sendEvent(view.viewport(), &drag_leave_event);

}

namespace {

// A view which can be moved to a screen with another device pixel ratio.
class ScaledPlaylistView : public PlaylistView {
 public:
  int device_pixel_ratio = 1;

 protected:
  int metric(const PaintDeviceMetric metric) const override {
    if (metric == PdmDevicePixelRatio) return device_pixel_ratio;
    if (metric == PdmDevicePixelRatioScaled) return static_cast<int>(device_pixel_ratio * devicePixelRatioFScale());
    return PlaylistView::metric(metric);
  }
};

// Remembers the device pixel ratio of the pixmap each row was last painted on, the rows are also painted directly on the view.
class DevicePixelRatioDelegate : public QStyledItemDelegate {
 public:
  using QStyledItemDelegate::QStyledItemDelegate;
  void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &idx) const override {
    if (const QPixmap *pixmap = dynamic_cast<const QPixmap*>(painter->device())) device_pixel_ratios[idx.row()] = pixmap->devicePixelRatio();
    QStyledItemDelegate::paint(painter, option, idx);
  }

  mutable QMap<int, qreal> device_pixel_ratios;
};

}  // namespace

// Regression test: copying without a current song, like after a search without matches, replaced the clipboard with empty text.
TEST_F(PlaylistViewTest, CopyWithoutCurrentSongKeepsClipboard) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  Song song(Song::Source::Stream);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl(u"https://example.com/song"_s));
  playlist.InsertSongs(SongList() << song);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  QClipboard *clipboard = QApplication::clipboard();
  clipboard->setText(u"Kept"_s);
  view.selectionModel()->clearCurrentIndex();
  ASSERT_FALSE(view.currentIndex().isValid());
  QTest::keyClick(&view, Qt::Key_C, Qt::ControlModifier);
  EXPECT_EQ(u"Kept"_s, clipboard->text());

  // The current song is copied.
  view.setCurrentIndex(view.model()->index(0, 0));
  QTest::keyClick(&view, Qt::Key_C, Qt::ControlModifier);
  EXPECT_TRUE(clipboard->text().contains(u"Title"_s));

}

// Regression test: the device pixel ratio was only read when the view was created, so the playing row, and all rows while dragging, were blurry after moving the window to a screen with another scale.
TEST_F(PlaylistViewTest, CachedRowsUseCurrentDevicePixelRatio) {

  {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kShowBars, true);
    s.setValue(PlaylistSettings::kGlowEffect, false);
    s.endGroup();
  }
  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeSong(u"A"_s) << MakeSong(u"B"_s));
  playlist.set_current_row(0);
  ScaledPlaylistView view;
  DevicePixelRatioDelegate delegate;
  view.setItemDelegate(&delegate);
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  view.setDragDropMode(QAbstractItemView::DragDrop);

  const auto painted_device_pixel_ratio = [&view, &delegate](const int row) {
    delegate.device_pixel_ratios.clear();
    view.viewport()->grab();
    // 0 when the row was not painted on a pixmap again.
    return delegate.device_pixel_ratios.value(row, 0);
  };

  // Only the playing row is cached.
  for (const int device_pixel_ratio : {2, 1, 2}) {
    SCOPED_TRACE(device_pixel_ratio);
    view.device_pixel_ratio = device_pixel_ratio;
    EXPECT_EQ(device_pixel_ratio, painted_device_pixel_ratio(0));
    EXPECT_EQ(0, painted_device_pixel_ratio(0));
  }

  // All rows are cached while dragging.
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
  const QPointF pos = view.visualRect(view.model()->index(1, 0)).center();
#else
  const QPoint pos = view.visualRect(view.model()->index(1, 0)).center();
#endif
  QMimeData mimedata;
  mimedata.setUrls(QList<QUrl>() << QUrl(u"https://example.com/song"_s));
  QDragEnterEvent drag_enter_event(pos, Qt::CopyAction, &mimedata, Qt::LeftButton, Qt::NoModifier);
  QCoreApplication::sendEvent(view.viewport(), &drag_enter_event);
  ASSERT_TRUE(drag_enter_event.isAccepted());
  QDragMoveEvent drag_move_event(pos, Qt::CopyAction, &mimedata, Qt::LeftButton, Qt::NoModifier);
  QCoreApplication::sendEvent(view.viewport(), &drag_move_event);
  for (const int device_pixel_ratio : {2, 1, 2}) {
    SCOPED_TRACE(device_pixel_ratio);
    view.device_pixel_ratio = device_pixel_ratio;
    EXPECT_EQ(device_pixel_ratio, painted_device_pixel_ratio(1));
    EXPECT_EQ(0, painted_device_pixel_ratio(1));
  }
  QDragLeaveEvent drag_leave_event;
  QCoreApplication::sendEvent(view.viewport(), &drag_leave_event);

}

// Regression test: the cached playing row was not drawn again when the focus changed, so the focus rectangle was missing, or still shown when another row or widget had focus.
TEST_F(PlaylistViewTest, CachedRowIsUpdatedWhenFocusChanges) {

  {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kShowBars, true);
    s.setValue(PlaylistSettings::kGlowEffect, false);
    s.endGroup();
  }
  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeSong(u"A"_s) << MakeSong(u"B"_s));
  playlist.set_current_row(0);
  QWidget window;
  PlaylistView *view = new PlaylistView(&window);
  QWidget *other_widget = new QWidget(&window);
  other_widget->setFocusPolicy(Qt::StrongFocus);
  DevicePixelRatioDelegate delegate;
  view->setItemDelegate(&delegate);
  view->setModel(playlist.filter());
  view->SetPlaylist(&playlist);
  view->setHeaderHidden(true);
  view->ReloadSettings();
  view->resize(300, 300);
  window.resize(400, 400);
  window.show();
  window.activateWindow();
  ASSERT_TRUE(QTest::qWaitForWindowActive(&window));

  const auto is_drawn_again = [view, &delegate]() {
    delegate.device_pixel_ratios.clear();
    view->viewport()->grab();
    return delegate.device_pixel_ratios.contains(0);
  };

  other_widget->setFocus();
  view->selectionModel()->setCurrentIndex(view->model()->index(0, 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
  ASSERT_FALSE(view->hasFocus());
  is_drawn_again();
  EXPECT_FALSE(is_drawn_again());

  // The playing row is the current row.
  view->setFocus();
  ASSERT_TRUE(view->hasFocus());
  EXPECT_TRUE(is_drawn_again());
  EXPECT_FALSE(is_drawn_again());

  // Another row gets the focus.
  view->selectionModel()->setCurrentIndex(view->model()->index(1, 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
  EXPECT_TRUE(is_drawn_again());
  EXPECT_FALSE(is_drawn_again());

  // All rows are drawn as inactive when the playlist loses the focus.
  other_widget->setFocus();
  ASSERT_FALSE(view->hasFocus());
  EXPECT_TRUE(is_drawn_again());
  EXPECT_FALSE(is_drawn_again());

}
