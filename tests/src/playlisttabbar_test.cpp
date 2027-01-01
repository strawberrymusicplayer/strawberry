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

#include <QCoreApplication>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QElapsedTimer>
#include <QIcon>
#include <QList>
#include <QMimeData>
#include <QPixmap>
#include <QPoint>
#include <QPointF>
#include <QSize>
#include <QString>
#include <QTest>
#include <QUrl>

#include "settings/settings.h"
#include "constants/playlistsettings.h"
#include "playlist/playlisttabbar.h"

using namespace Qt::Literals::StringLiterals;

namespace {

class PlaylistTabBarTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // Don't ask before closing, the tab bar has no playlist manager to check the playlists.
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kWarnClosePlaylist, false);
    s.endGroup();

    tab_bar_.InsertTab(1, 0, u"Playlist 1"_s, false);
    tab_bar_.InsertTab(2, 1, u"Playlist 2"_s, false);
    tab_bar_.InsertTab(3, 2, u"Playlist 3"_s, false);

    // The playlist container removes the tab when the playlist manager has closed the playlist.
    QObject::connect(&tab_bar_, &PlaylistTabBar::Close, &tab_bar_, [this](const int id) { tab_bar_.RemoveTab(id); });
  }

  void TearDown() override {
    Settings().remove(QLatin1String(PlaylistSettings::kSettingsGroup));
  }

  int CurrentId() const { return tab_bar_.tabData(tab_bar_.currentIndex()).toInt(); }

  PlaylistTabBar tab_bar_;
};

// Counts the tabs laid out, every tab is measured when the tabs are laid out.
class CountingPlaylistTabBar : public PlaylistTabBar {
 public:
  int tab_size_hints() const { return tab_size_hints_; }
  void reset_tab_size_hints() { tab_size_hints_ = 0; }

 protected:
  QSize tabSizeHint(const int index) const override {
    ++tab_size_hints_;
    return PlaylistTabBar::tabSizeHint(index);
  }

 private:
  mutable int tab_size_hints_ = 0;
};

QIcon MakeIcon(const Qt::GlobalColor color) {
  QPixmap pixmap(16, 16);
  pixmap.fill(color);
  return QIcon(pixmap);
}

// Regression test: setting the icon of the active playlist set the icon of every tab, which laid out all the tabs for every tab, so playing and pausing was slow with many playlists.
TEST(PlaylistTabBarActiveIconTest, ChangingActiveIconDoesNotLayOutTabsForEveryTab) {

  constexpr int kTabs = 50;
  CountingPlaylistTabBar tab_bar;
  for (int i = 0; i < kTabs; ++i) {
    tab_bar.InsertTab(i + 1, i, u"Playlist %1"_s.arg(i + 1), false);
  }
  // The tabs are only laid out when the tab bar is visible.
  tab_bar.show();

  const QIcon play_icon = MakeIcon(Qt::green);
  const QIcon pause_icon = MakeIcon(Qt::red);

  // Laying out the tabs measures each tab twice, each change of the icons can lay out the tabs once.
  tab_bar.reset_tab_size_hints();
  tab_bar.SetActiveIcon(5, play_icon);
  EXPECT_LE(tab_bar.tab_size_hints(), 2 * kTabs);

  // Changing the icon of the tab with an icon doesn't lay out the tabs.
  tab_bar.reset_tab_size_hints();
  tab_bar.SetActiveIcon(5, pause_icon);
  EXPECT_EQ(0, tab_bar.tab_size_hints());

  tab_bar.reset_tab_size_hints();
  tab_bar.SetActiveIcon(7, play_icon);
  EXPECT_LE(tab_bar.tab_size_hints(), 4 * kTabs);

  for (int i = 0; i < kTabs; ++i) {
    EXPECT_EQ(i == tab_bar.index_of(7), !tab_bar.tabIcon(i).isNull()) << i;
  }
  EXPECT_EQ(play_icon.cacheKey(), tab_bar.tabIcon(tab_bar.index_of(7)).cacheKey());

  // Stopped.
  tab_bar.reset_tab_size_hints();
  tab_bar.SetActiveIcon(7, QIcon());
  EXPECT_LE(tab_bar.tab_size_hints(), 2 * kTabs);
  for (int i = 0; i < kTabs; ++i) {
    EXPECT_TRUE(tab_bar.tabIcon(i).isNull()) << i;
  }

}

// Regression test: closing a tab which wasn't the current tab, like with its close button, switched to the tab left of it.
TEST_F(PlaylistTabBarTest, ClosingOtherTabKeepsCurrentTab) {

  tab_bar_.setCurrentIndex(0);
  ASSERT_EQ(1, CurrentId());

  Q_EMIT tab_bar_.tabCloseRequested(2);

  ASSERT_EQ(2, tab_bar_.count());
  EXPECT_EQ(1, CurrentId());

}

// Closing the current tab selects the tab left of it.
TEST_F(PlaylistTabBarTest, ClosingCurrentTabSelectsTabLeftOfIt) {

  tab_bar_.setCurrentIndex(2);
  ASSERT_EQ(3, CurrentId());

  Q_EMIT tab_bar_.tabCloseRequested(2);

  ASSERT_EQ(2, tab_bar_.count());
  EXPECT_EQ(2, CurrentId());

}

// Regression test: the time before a hovered tab is selected when dragging wasn't started again for the next tab, so a tab which was only just reached was selected.
TEST_F(PlaylistTabBarTest, DraggingToNextTabStartsHoverTimeAgain) {

  tab_bar_.resize(tab_bar_.sizeHint());
  tab_bar_.show();
  tab_bar_.setCurrentIndex(0);
  ASSERT_EQ(1, CurrentId());

  QMimeData mimedata;
  mimedata.setUrls(QList<QUrl>() << QUrl(u"https://example.com/song"_s));
  const auto tab_center = [this](const int index) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    return QPointF(tab_bar_.tabRect(index).center());
#else
    return tab_bar_.tabRect(index).center();
#endif
  };
  const auto drag_move = [this, &mimedata, tab_center](const int index) {
    QDragMoveEvent event(tab_center(index), Qt::CopyAction, &mimedata, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&tab_bar_, &event);
  };
  QDragEnterEvent drag_enter_event(tab_center(1), Qt::CopyAction, &mimedata, Qt::LeftButton, Qt::NoModifier);
  QCoreApplication::sendEvent(&tab_bar_, &drag_enter_event);
  ASSERT_TRUE(drag_enter_event.isAccepted());

  // No events are handled while sleeping, so the tab can't be selected before moving to the next tab.
  drag_move(1);
  QTest::qSleep(300);
  drag_move(2);
  QElapsedTimer hover_time;
  hover_time.start();
  ASSERT_TRUE(QTest::qWaitFor([this]() { return CurrentId() != 1; }, 5000));
  EXPECT_EQ(3, CurrentId());
  // The timer can be up to 5% early.
  EXPECT_GE(hover_time.elapsed(), 450);

  // Moving within the tab doesn't start the time again, so the tab is selected right away when the time has passed.
  drag_move(1);
  QTest::qSleep(600);
  drag_move(1);
  QCoreApplication::processEvents();
  EXPECT_EQ(2, CurrentId());

}

}  // namespace
