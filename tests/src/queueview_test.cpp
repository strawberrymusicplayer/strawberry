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

#include <QWidget>
#include <QVBoxLayout>
#include <QTreeView>
#include <QToolButton>
#include <QModelIndex>
#include <QModelIndexList>
#include <QMetaObject>
#include <QString>
#include <QUrl>
#include <QTest>

#include "core/song.h"
#include "playlist/playlist.h"
#include "queue/queue.h"
#include "queue/queueview.h"

using namespace Qt::Literals::StringLiterals;

namespace {

Song MakeSong(const QString &title) {

  Song song;
  song.Init(title, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl::fromLocalFile(u"/music/"_s + title + u".flac"_s));
  return song;

}

// Regression test: the delete key was a shortcut of the remove button for the whole window, so with songs selected in the queue, pressing it in the playlist removed those songs from the queue instead of removing the songs selected in the playlist.
TEST(QueueViewTest, DeleteKeyOnlyRemovesFromQueueWhenQueueHasFocus) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeSong(u"First"_s) << MakeSong(u"Second"_s));
  playlist.queue()->ToggleTracks(QModelIndexList() << playlist.index(0, 0) << playlist.index(1, 0));
  ASSERT_EQ(2, playlist.queue()->rowCount());

  // The window has the queue and another view, like the playlist.
  QWidget window;
  QVBoxLayout *layout = new QVBoxLayout(&window);
  QueueView *queue_view = new QueueView(&window);
  QTreeView *other_view = new QTreeView(&window);
  layout->addWidget(queue_view);
  layout->addWidget(other_view);
  QMetaObject::invokeMethod(queue_view, "CurrentPlaylistChanged", Qt::DirectConnection, Q_ARG(Playlist*, &playlist));
  window.show();
  ASSERT_TRUE(QTest::qWaitForWindowActive(&window));

  QTreeView *queue_list = queue_view->findChild<QTreeView*>(u"list"_s);
  ASSERT_TRUE(queue_list);
  queue_list->selectAll();
  ASSERT_TRUE(queue_view->findChild<QToolButton*>(u"remove"_s)->isEnabled());

  other_view->setFocus();
  ASSERT_TRUE(QTest::qWaitFor([other_view]() { return other_view->hasFocus(); }));
  QTest::keyClick(other_view, Qt::Key_Delete);
  EXPECT_EQ(2, playlist.queue()->rowCount());

  queue_list->setFocus();
  ASSERT_TRUE(QTest::qWaitFor([queue_list]() { return queue_list->hasFocus(); }));
  QTest::keyClick(queue_list, Qt::Key_Delete);
  EXPECT_EQ(0, playlist.queue()->rowCount());

}

}  // namespace
