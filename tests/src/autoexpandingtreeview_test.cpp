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

#include "gtest_include.h"

#include <QObject>
#include <QString>
#include <QPoint>
#include <QMimeData>
#include <QModelIndex>
#include <QModelIndexList>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QItemSelectionModel>
#include <QTest>
#include <QEvent>
#include <QStyle>
#include <QStyleOption>
#include <QProxyStyle>

#include "core/mimedata.h"
#include "widgets/autoexpandingtreeview.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// Mime data which counts how many objects are alive, so a test can see if one is not deleted.
class TrackedMimeData : public MimeData {
 public:
  TrackedMimeData() { ++alive_; }
  ~TrackedMimeData() override { --alive_; }
  static int alive_;
};

int TrackedMimeData::alive_ = 0;

class TrackedMimeDataModel : public QStandardItemModel {
 public:
  QMimeData *mimeData(const QModelIndexList &indexes) const override {
    Q_UNUSED(indexes)
    return new TrackedMimeData;
  }
};

class AutoExpandingTreeViewTest : public ::testing::Test {
 protected:
  void SetUp() override {

    TrackedMimeData::alive_ = 0;
    model_.appendRow(new QStandardItem(u"Playlist"_s));
    view_.setModel(&model_);
    view_.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&view_));
    index_ = model_.index(0, 0);
    view_.selectionModel()->select(index_, QItemSelectionModel::ClearAndSelect);

  }

  void MiddleClick() {
    QTest::mouseClick(view_.viewport(), Qt::MiddleButton, Qt::NoModifier, view_.visualRect(index_).center());
  }

  TrackedMimeDataModel model_;
  AutoExpandingTreeView view_;
  QModelIndex index_;
};

// Regression test: the mime data was leaked when nothing was connected to AddToPlaylistSignal, like in the playlists tab.
TEST_F(AutoExpandingTreeViewTest, DoubleClickWithoutReceiverDoesNotLeak) {

  Q_EMIT view_.doubleClicked(index_);

  EXPECT_EQ(0, TrackedMimeData::alive_);

}

// Regression test: the mime data was leaked when nothing was connected to AddToPlaylistSignal, like in the playlists tab.
TEST_F(AutoExpandingTreeViewTest, MiddleClickWithoutReceiverDoesNotLeak) {

  MiddleClick();

  EXPECT_EQ(0, TrackedMimeData::alive_);

}

TEST_F(AutoExpandingTreeViewTest, DoubleClickAddsToPlaylist) {

  int received = 0;
  bool from_doubleclick = false;
  QObject::connect(&view_, &AutoExpandingTreeView::AddToPlaylistSignal, &view_, [&received, &from_doubleclick](QMimeData *q_mimedata) {
    ++received;
    if (MimeData *mimedata = qobject_cast<MimeData*>(q_mimedata)) {
      from_doubleclick = mimedata->from_doubleclick_;
    }
    delete q_mimedata;
  });

  Q_EMIT view_.doubleClicked(index_);

  EXPECT_EQ(1, received);
  EXPECT_TRUE(from_doubleclick);
  EXPECT_EQ(0, TrackedMimeData::alive_);

}

TEST_F(AutoExpandingTreeViewTest, MiddleClickEnqueues) {

  int received = 0;
  bool enqueue_now = false;
  QObject::connect(&view_, &AutoExpandingTreeView::AddToPlaylistSignal, &view_, [&received, &enqueue_now](QMimeData *q_mimedata) {
    ++received;
    if (MimeData *mimedata = qobject_cast<MimeData*>(q_mimedata)) {
      enqueue_now = mimedata->enqueue_now_;
    }
    delete q_mimedata;
  });

  MiddleClick();

  EXPECT_EQ(1, received);
  EXPECT_TRUE(enqueue_now);
  EXPECT_EQ(0, TrackedMimeData::alive_);

}

// The view with its state, which is protected.
class StateAutoExpandingTreeView : public AutoExpandingTreeView {
 public:
  bool IsAnimating() const { return state() == AnimatingState; }
  bool IsIdle() const { return state() == NoState; }
};

// A style which expands and collapses items on the release of the mouse button, like the macOS style, the other styles do it on the press, which the view ignores while it's animating.
class ReleaseExpandStyle : public QProxyStyle {
 public:
  int styleHint(const StyleHint hint, const QStyleOption *option, const QWidget *widget, QStyleHintReturn *return_data) const override {
    if (hint == SH_ListViewExpand_SelectMouseType) return QEvent::MouseButtonRelease;
    return QProxyStyle::styleHint(hint, option, widget, return_data);
  }
};

class AutoExpandingTreeViewExpandTest : public ::testing::Test {
 protected:
  void SetUp() override {

    for (const QString &artist : {u"Artist 1"_s, u"Artist 2"_s}) {
      QStandardItem *artist_item = new QStandardItem(artist);
      artist_item->appendRow(new QStandardItem(artist + u" song"_s));
      model_.appendRow(artist_item);
    }
    view_.setModel(&model_);
    view_.setAnimated(false);
    view_.resize(400, 300);
    view_.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&view_));
    view_.expand(model_.index(0, 0));

  }

  QPoint ItemCenter(const QModelIndex &idx) const { return view_.visualRect(idx).center(); }

  ReleaseExpandStyle release_expand_style_;
  QStandardItemModel model_;
  StateAutoExpandingTreeView view_;
};

// Regression test: the click after a double-click was ignored, the release of a double-click was a click before Qt 6.2, but it's no longer a click.
TEST_F(AutoExpandingTreeViewExpandTest, ClickAfterDoubleClickExpands) {

  const QModelIndex song_index = model_.index(0, 0, model_.index(0, 0));
  const QModelIndex artist_index = model_.index(1, 0);
  ASSERT_FALSE(view_.isExpanded(artist_index));
  int double_clicked = 0;
  QObject::connect(&view_, &AutoExpandingTreeView::doubleClicked, &view_, [&double_clicked]() { ++double_clicked; });

  // The events of a double-click, QTest::mouseDClick() only sends the double-click event.
  QTest::mouseClick(view_.viewport(), Qt::LeftButton, Qt::NoModifier, ItemCenter(song_index));
  QTest::mouseDClick(view_.viewport(), Qt::LeftButton, Qt::NoModifier, ItemCenter(song_index));
  QTest::mouseRelease(view_.viewport(), Qt::LeftButton, Qt::NoModifier, ItemCenter(song_index));
  QTest::mouseClick(view_.viewport(), Qt::LeftButton, Qt::NoModifier, ItemCenter(artist_index), 1000);

  ASSERT_EQ(1, double_clicked);
  EXPECT_TRUE(view_.isExpanded(artist_index));

}

// Regression test: the Enter key emits doubleClicked in the collection view without a mouse release, so the next click was ignored.
TEST_F(AutoExpandingTreeViewExpandTest, ClickAfterDoubleClickedWithoutReleaseExpands) {

  const QModelIndex song_index = model_.index(0, 0, model_.index(0, 0));
  const QModelIndex artist_index = model_.index(1, 0);
  ASSERT_FALSE(view_.isExpanded(artist_index));

  Q_EMIT view_.doubleClicked(song_index);
  QTest::mouseClick(view_.viewport(), Qt::LeftButton, Qt::NoModifier, ItemCenter(artist_index));

  EXPECT_TRUE(view_.isExpanded(artist_index));

}

// Regression test: the double-click arrives while the item expanded by the first click is animating, then the release of the double-click is a click with the macOS style, which collapsed the item again.
TEST_F(AutoExpandingTreeViewExpandTest, DoubleClickWhileAnimatingKeepsItemExpanded) {

  const QModelIndex artist_index = model_.index(1, 0);
  ASSERT_FALSE(view_.isExpanded(artist_index));
  view_.setStyle(&release_expand_style_);
  view_.setAnimated(true);
  int double_clicked = 0;
  QObject::connect(&view_, &AutoExpandingTreeView::doubleClicked, &view_, [&double_clicked]() { ++double_clicked; });

  QTest::mouseClick(view_.viewport(), Qt::LeftButton, Qt::NoModifier, ItemCenter(artist_index));
  ASSERT_TRUE(view_.isExpanded(artist_index));
  ASSERT_TRUE(view_.IsAnimating());
  QTest::mousePress(view_.viewport(), Qt::LeftButton, Qt::NoModifier, ItemCenter(artist_index));
  QTest::mouseDClick(view_.viewport(), Qt::LeftButton, Qt::NoModifier, ItemCenter(artist_index));
  QTest::mouseRelease(view_.viewport(), Qt::LeftButton, Qt::NoModifier, ItemCenter(artist_index));

  EXPECT_EQ(1, double_clicked);
  EXPECT_TRUE(view_.isExpanded(artist_index));

  // The next click is not ignored.
  for (int i = 0; i < 50 && !view_.IsIdle(); ++i) QTest::qWait(100);
  ASSERT_TRUE(view_.IsIdle());
  QTest::mouseClick(view_.viewport(), Qt::LeftButton, Qt::NoModifier, ItemCenter(artist_index), 1000);
  EXPECT_FALSE(view_.isExpanded(artist_index));

}

// Regression test: the left arrow key on a song selected the artist, and also collapsed it.
TEST_F(AutoExpandingTreeViewExpandTest, LeftKeySelectsParentBeforeCollapsingIt) {

  const QModelIndex artist_index = model_.index(0, 0);
  const QModelIndex song_index = model_.index(0, 0, artist_index);
  ASSERT_TRUE(view_.isExpanded(artist_index));
  view_.setCurrentIndex(song_index);

  QTest::keyClick(&view_, Qt::Key_Left);
  EXPECT_EQ(artist_index, view_.currentIndex());
  EXPECT_TRUE(view_.isExpanded(artist_index));

  QTest::keyClick(&view_, Qt::Key_Left);
  EXPECT_EQ(artist_index, view_.currentIndex());
  EXPECT_FALSE(view_.isExpanded(artist_index));

}

TEST_F(AutoExpandingTreeViewExpandTest, ClickWithModifierDoesNotExpand) {

  const QModelIndex artist_index = model_.index(1, 0);

  QTest::mouseClick(view_.viewport(), Qt::LeftButton, Qt::ControlModifier, ItemCenter(artist_index));
  EXPECT_FALSE(view_.isExpanded(artist_index));

  QTest::mouseClick(view_.viewport(), Qt::LeftButton, Qt::NoModifier, ItemCenter(artist_index), 1000);
  EXPECT_TRUE(view_.isExpanded(artist_index));

}

}  // namespace
