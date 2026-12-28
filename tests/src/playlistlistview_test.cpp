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

#include <QtGlobal>
#include <QCoreApplication>
#include <QByteArray>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEvent>
#include <QItemSelectionModel>
#include <QMimeData>
#include <QModelIndex>
#include <QObject>
#include <QPaintEvent>
#include <QPoint>
#include <QPointF>
#include <QRegion>
#include <QSignalSpy>
#include <QStandardItem>
#include <QString>
#include <QTest>

#include "playlist/playlist.h"
#include "playlist/playlistlistmodel.h"
#include "playlist/playlistlistview.h"

using namespace Qt::Literals::StringLiterals;

namespace {

#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
using DragPosition = QPointF;
#else
using DragPosition = QPoint;
#endif

// Collects the region painted in a widget.
class PaintedRegion : public QObject {
 public:
  bool eventFilter(QObject *object, QEvent *event) override {
    if (event->type() == QEvent::Paint) region += static_cast<QPaintEvent*>(event)->region();
    return QObject::eventFilter(object, event);
  }

  QRegion region;
};

// Regression test: the rows were not repainted when the selection changed without changing the current item, so they were still shown as selected, or not selected.
TEST(PlaylistListViewTest, SelectionChangeRepaintsRows) {

  PlaylistListModel model;
  for (int i = 1; i <= 3; ++i) {
    model.invisibleRootItem()->appendRow(model.NewPlaylist(u"Playlist %1"_s.arg(i), i));
  }

  PlaylistListView view;
  view.setModel(&model);
  view.setSelectionMode(QAbstractItemView::ExtendedSelection);
  view.resize(300, 300);
  view.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&view));
  QTest::qWait(100);

  PaintedRegion painted;
  view.viewport()->installEventFilter(&painted);
  QSignalSpy spy_selected(&view, &PlaylistListView::ItemsSelectedChanged);

  const QModelIndex idx = model.index(1, 0);
  const QPoint position = view.visualRect(idx).center();
  ASSERT_TRUE(view.viewport()->rect().contains(position));

  // Nothing is painted without a change.
  QCoreApplication::processEvents();
  ASSERT_TRUE(painted.region.isEmpty());

  view.selectionModel()->select(idx, QItemSelectionModel::Select);
  EXPECT_TRUE(QTest::qWaitFor([&painted, position]() { return painted.region.contains(position); }, 2000));
  ASSERT_EQ(1, spy_selected.count());
  EXPECT_TRUE(spy_selected.first().first().toBool());
  EXPECT_TRUE(view.ItemsSelected());

  painted.region = QRegion();
  view.selectionModel()->clearSelection();
  EXPECT_TRUE(QTest::qWaitFor([&painted, position]() { return painted.region.contains(position); }, 2000));
  ASSERT_EQ(2, spy_selected.count());
  EXPECT_FALSE(spy_selected.last().first().toBool());
  EXPECT_FALSE(view.ItemsSelected());

}

// Regression test: a playlist wasn't opened when holding dragged songs over it when it was already the current item, like after clicking it, or after dragging over it before.
TEST(PlaylistListViewTest, HoldingDraggedSongsOverCurrentItemOpensPlaylist) {

  PlaylistListModel model;
  for (int i = 1; i <= 3; ++i) {
    model.invisibleRootItem()->appendRow(model.NewPlaylist(u"Playlist %1"_s.arg(i), i));
  }

  PlaylistListView view;
  view.setModel(&model);
  view.setAcceptDrops(true);
  view.setDragDropMode(QAbstractItemView::DragDrop);
  view.resize(300, 300);
  view.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&view));

  QMimeData mimedata;
  mimedata.setData(QLatin1String(Playlist::kRowsMimetype), QByteArray("rows"));

  const auto drag_enter = [&view, &mimedata](const DragPosition position) {
    QDragEnterEvent event(position, Qt::CopyAction | Qt::MoveAction, &mimedata, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &event);
    EXPECT_TRUE(event.isAccepted());
  };
  const auto drag_move = [&view, &mimedata](const DragPosition position) {
    QDragMoveEvent event(position, Qt::CopyAction | Qt::MoveAction, &mimedata, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &event);
    EXPECT_TRUE(event.isAccepted());
    EXPECT_EQ(Qt::CopyAction, event.dropAction());
  };
  const auto drag_leave = [&view]() {
    QDragLeaveEvent event;
    QCoreApplication::sendEvent(view.viewport(), &event);
  };

  // Longer than the time the songs must be held.
  constexpr int kWaitMsec = 900;

  QSignalSpy spy_open(&view, &PlaylistListView::doubleClicked);
  const QModelIndex idx = model.index(1, 0);
  const QPoint position = view.visualRect(idx).center();

  // The item is already current, like after clicking it.
  view.setCurrentIndex(idx);
  drag_enter(position);
  drag_move(position);
  EXPECT_TRUE(QTest::qWaitFor([&spy_open]() { return spy_open.count() > 0; }, 5000));
  ASSERT_EQ(1, spy_open.count());
  EXPECT_EQ(idx, spy_open.first().first().toModelIndex());

  // It's only opened once while the songs are held over it.
  drag_move(position + QPoint(1, 0));
  QTest::qWait(kWaitMsec);
  EXPECT_EQ(1, spy_open.count());

  // It's not opened when the songs are dragged out of the view first, but it is when they are dragged back.
  drag_leave();
  drag_enter(position);
  drag_move(position);
  drag_leave();
  QTest::qWait(kWaitMsec);
  EXPECT_EQ(1, spy_open.count());
  drag_enter(position);
  drag_move(position);
  EXPECT_TRUE(QTest::qWaitFor([&spy_open]() { return spy_open.count() > 1; }, 5000));
  EXPECT_EQ(2, spy_open.count());

  // Nothing is opened or dropped below the items.
  QSignalSpy spy_dropped(&view, &PlaylistListView::ItemMimeDataDroppedSignal);
  const QPoint empty_position(position.x(), view.viewport()->height() - 5);
  ASSERT_FALSE(view.indexAt(empty_position).isValid());
  drag_move(empty_position);
  QTest::qWait(kWaitMsec);
  EXPECT_EQ(2, spy_open.count());
  {
    QDropEvent event(empty_position, Qt::CopyAction | Qt::MoveAction, &mimedata, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &event);
  }
  EXPECT_EQ(0, spy_dropped.count());

  // It's not opened after the songs are dropped on it.
  drag_enter(position);
  drag_move(position);
  {
    QDropEvent event(position, Qt::CopyAction | Qt::MoveAction, &mimedata, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &event);
  }
  EXPECT_EQ(1, spy_dropped.count());
  QTest::qWait(kWaitMsec);
  EXPECT_EQ(2, spy_open.count());

}

// Regression test: a collapsed folder wasn't expanded when holding dragged songs over it, so the songs couldn't be dropped on a playlist inside it.
TEST(PlaylistListViewTest, HoldingDraggedSongsOverFolderExpandsIt) {

  PlaylistListModel model;
  QStandardItem *folder = model.NewFolder(u"Folder"_s);
  QStandardItem *subfolder = model.NewFolder(u"Subfolder"_s);
  QStandardItem *playlist = model.NewPlaylist(u"Playlist"_s, 1);
  subfolder->appendRow(playlist);
  folder->appendRow(subfolder);
  model.invisibleRootItem()->appendRow(folder);

  PlaylistListView view;
  view.setModel(&model);
  view.setAcceptDrops(true);
  view.setDragDropMode(QAbstractItemView::DragDrop);
  view.resize(300, 300);
  view.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&view));

  QMimeData mimedata;
  mimedata.setData(QLatin1String(Playlist::kRowsMimetype), QByteArray("rows"));

  const auto drag_move = [&view, &mimedata](const QModelIndex &idx) {
    const DragPosition position = view.visualRect(idx).center();
    QDragMoveEvent event(position, Qt::CopyAction | Qt::MoveAction, &mimedata, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &event);
    EXPECT_EQ(idx, view.currentIndex());
  };

  // Longer than the time the songs must be held.
  constexpr int kWaitMsec = 900;

  QSignalSpy spy_open(&view, &PlaylistListView::doubleClicked);
  QSignalSpy spy_dropped(&view, &PlaylistListView::ItemMimeDataDroppedSignal);

  {
    QDragEnterEvent event(DragPosition(view.visualRect(folder->index()).center()), Qt::CopyAction | Qt::MoveAction, &mimedata, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &event);
    EXPECT_TRUE(event.isAccepted());
  }

  // Only the folder the songs are held over is expanded.
  drag_move(folder->index());
  EXPECT_FALSE(view.isExpanded(folder->index()));
  ASSERT_TRUE(QTest::qWaitFor([&view, folder]() { return view.isExpanded(folder->index()); }, 5000));
  EXPECT_FALSE(view.isExpanded(subfolder->index()));

  // The items inside can be hovered when the folder is expanded, which is animated.
  QTest::qWait(kWaitMsec);
  drag_move(subfolder->index());
  ASSERT_TRUE(QTest::qWaitFor([&view, subfolder]() { return view.isExpanded(subfolder->index()); }, 5000));

  // An expanded folder is not collapsed.
  QTest::qWait(kWaitMsec);
  drag_move(folder->index());
  QTest::qWait(kWaitMsec);
  EXPECT_TRUE(view.isExpanded(folder->index()));
  EXPECT_EQ(0, spy_open.count());

  // The songs can be dropped on the playlist inside.
  drag_move(playlist->index());
  {
    QDropEvent event(DragPosition(view.visualRect(playlist->index()).center()), Qt::CopyAction | Qt::MoveAction, &mimedata, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &event);
  }
  ASSERT_EQ(1, spy_dropped.count());
  EXPECT_EQ(playlist->index(), spy_dropped.first().first().toModelIndex());

}

}  // namespace
