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
#include <QEvent>
#include <QItemSelectionModel>
#include <QModelIndex>
#include <QObject>
#include <QPaintEvent>
#include <QRegion>
#include <QSignalSpy>
#include <QString>
#include <QTest>

#include "playlist/playlistlistmodel.h"
#include "playlist/playlistlistview.h"

using namespace Qt::Literals::StringLiterals;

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

}  // namespace
