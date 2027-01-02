/*
 * Strawberry Music Player
 * Copyright 2026-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QObject>
#include <QMimeData>
#include <QRect>
#include <QPoint>
#include <QPointF>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QWidget>
#include <QAction>
#include <QCoreApplication>
#include <QEvent>
#include <QKeySequence>
#include <QVBoxLayout>
#include <QTreeView>
#include <QHeaderView>
#include <QToolButton>
#include <QModelIndex>
#include <QModelIndexList>
#include <QItemSelectionModel>
#include <QList>
#include <QSignalSpy>
#include <QMetaObject>
#include <QString>
#include <QUrl>
#include <QTest>

#include "includes/scoped_ptr.h"
#include "core/song.h"
#include "playlist/playlist.h"
#include "queue/queue.h"
#include "queue/queueview.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// Counts how many times the widget is enabled or disabled.
class EnabledChangeCounter : public QObject {
 public:
  explicit EnabledChangeCounter(QWidget *widget) : count_(0) { widget->installEventFilter(this); }

  int count() const { return count_; }

 protected:
  bool eventFilter(QObject *object, QEvent *e) override {
    if (e->type() == QEvent::EnabledChange) ++count_;
    return QObject::eventFilter(object, e);
  }

 private:
  int count_;
};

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

// Regression test: Ctrl+Up and Ctrl+Down were shortcuts of the move buttons for the whole window, so pressing them in the playlist moved the song selected in the queue.
TEST(QueueViewTest, MoveKeysOnlyMoveSongsWhenQueueHasFocus) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeSong(u"First"_s) << MakeSong(u"Second"_s) << MakeSong(u"Third"_s));
  playlist.queue()->ToggleTracks(QModelIndexList() << playlist.index(0, 0) << playlist.index(1, 0) << playlist.index(2, 0));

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
  queue_list->setCurrentIndex(playlist.queue()->index(1, 0));
  ASSERT_TRUE(queue_view->findChild<QToolButton*>(u"move_up"_s)->isEnabled());
  ASSERT_TRUE(queue_view->findChild<QToolButton*>(u"move_down"_s)->isEnabled());

  const QSignalSpy spy_moved(playlist.queue(), &Queue::layoutChanged);
  other_view->setFocus();
  ASSERT_TRUE(QTest::qWaitFor([other_view]() { return other_view->hasFocus(); }));
  for (const Qt::Key key : {Qt::Key_Up, Qt::Key_Down}) {
    QTest::keyClick(other_view, key, Qt::ControlModifier);
    // The shortcut of a button clicks the button after a moment.
    QTest::qWait(300);
    EXPECT_EQ(0, spy_moved.count());
  }

  queue_list->setFocus();
  ASSERT_TRUE(QTest::qWaitFor([queue_list]() { return queue_list->hasFocus(); }));
  QTest::keyClick(queue_list, Qt::Key_Down, Qt::ControlModifier);
  EXPECT_EQ(1, spy_moved.count());
  EXPECT_EQ(2, playlist.queue()->PositionOf(playlist.index(1, 0)));

}

// Regression test: the shortcuts of the move buttons were swapped, so Ctrl+Up moved the selected song down, and Ctrl+Down moved it up.
TEST(QueueViewTest, MoveShortcutsMoveInDirectionOfArrow) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeSong(u"First"_s) << MakeSong(u"Second"_s) << MakeSong(u"Third"_s));
  playlist.queue()->ToggleTracks(QModelIndexList() << playlist.index(0, 0) << playlist.index(1, 0) << playlist.index(2, 0));
  ASSERT_EQ(3, playlist.queue()->rowCount());

  QueueView queue_view;
  QMetaObject::invokeMethod(&queue_view, "CurrentPlaylistChanged", Qt::DirectConnection, Q_ARG(Playlist*, &playlist));
  queue_view.show();
  ASSERT_TRUE(QTest::qWaitForWindowActive(&queue_view));

  QTreeView *queue_list = queue_view.findChild<QTreeView*>(u"list"_s);
  ASSERT_TRUE(queue_list);
  queue_list->setFocus();
  ASSERT_TRUE(QTest::qWaitFor([queue_list]() { return queue_list->hasFocus(); }));
  queue_list->setCurrentIndex(playlist.queue()->index(1, 0));

  // The second song in the playlist is the one which is moved.
  const auto position = [&playlist]() { return playlist.queue()->PositionOf(playlist.index(1, 0)); };
  ASSERT_EQ(1, position());
  const auto wait_for_move = [position](const int old_position) { return QTest::qWaitFor([position, old_position]() { return position() != old_position; }, 5000); };

  QTest::keyClick(queue_list, Qt::Key_Up, Qt::ControlModifier);
  EXPECT_TRUE(wait_for_move(1));
  EXPECT_EQ(0, position());

  QTest::keyClick(queue_list, Qt::Key_Down, Qt::ControlModifier);
  EXPECT_TRUE(wait_for_move(0));
  EXPECT_EQ(1, position());

  QTest::keyClick(queue_list, Qt::Key_Down, Qt::ControlModifier);
  EXPECT_TRUE(wait_for_move(1));
  EXPECT_EQ(2, position());

}

// Regression test: the selected songs were moved one at a time, each time updating the whole queue, which was slow with many songs.
TEST(QueueViewTest, SelectedSongsAreMovedTogether) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  QModelIndexList indexes;
  for (const QString &title : {u"A"_s, u"B"_s, u"C"_s, u"D"_s, u"E"_s, u"F"_s, u"G"_s}) songs << MakeSong(title);
  playlist.InsertSongs(songs);
  for (int row = 0; row < playlist.rowCount(); ++row) indexes << playlist.index(row, 0);
  Queue *queue = playlist.queue();
  queue->ToggleTracks(indexes);
  ASSERT_EQ(7, queue->rowCount());

  QueueView queue_view;
  QMetaObject::invokeMethod(&queue_view, "CurrentPlaylistChanged", Qt::DirectConnection, Q_ARG(Playlist*, &playlist));
  QTreeView *queue_list = queue_view.findChild<QTreeView*>(u"list"_s);
  QToolButton *move_up = queue_view.findChild<QToolButton*>(u"move_up"_s);
  QToolButton *move_down = queue_view.findChild<QToolButton*>(u"move_down"_s);
  ASSERT_TRUE(queue_list && move_up && move_down);

  const auto titles = [&playlist, queue]() {
    QString ret;
    for (int row = 0; row < queue->rowCount(); ++row) ret += playlist.item_at(queue->mapToSource(queue->index(row, 0)).row())->EffectiveMetadata().title();
    return ret;
  };
  const auto selected_titles = [&playlist, queue, queue_list]() {
    QString ret;
    for (int row = 0; row < queue->rowCount(); ++row) {
      const QModelIndex idx = queue->index(row, 0);
      if (queue_list->selectionModel()->isSelected(idx)) ret += playlist.item_at(queue->mapToSource(idx).row())->EffectiveMetadata().title();
    }
    return ret;
  };

  // Songs which are next to each other, and one on its own.
  for (const int row : {2, 3, 5}) queue_list->selectionModel()->select(queue->index(row, 0), QItemSelectionModel::Select | QItemSelectionModel::Rows);
  ASSERT_EQ(u"CDF"_s, selected_titles());
  QSignalSpy spy(queue, &Queue::layoutChanged);

  move_up->click();
  EXPECT_EQ(u"ACDBFEG"_s, titles());
  EXPECT_EQ(u"CDF"_s, selected_titles());
  EXPECT_EQ(1, spy.count());

  move_up->click();
  EXPECT_EQ(u"CDAFBEG"_s, titles());
  EXPECT_EQ(2, spy.count());
  // The first song can't be moved further up.
  EXPECT_FALSE(move_up->isEnabled());

  spy.clear();
  move_down->click();
  EXPECT_EQ(u"ACDBFEG"_s, titles());
  EXPECT_EQ(u"CDF"_s, selected_titles());
  EXPECT_EQ(1, spy.count());
  move_down->click();
  EXPECT_EQ(u"ABCDEFG"_s, titles());
  move_down->click();
  EXPECT_EQ(u"ABECDGF"_s, titles());
  EXPECT_EQ(u"CDF"_s, selected_titles());
  EXPECT_EQ(3, spy.count());
  // The last song can't be moved further down.
  EXPECT_FALSE(move_down->isEnabled());

}

// Regression test: the clear button had the same shortcut as the action to clear the playlist, so with songs in the queue, the shortcut was ambiguous and did nothing.
TEST(QueueViewTest, ClearPlaylistShortcutWorksWithSongsInQueue) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeSong(u"First"_s) << MakeSong(u"Second"_s));
  playlist.queue()->ToggleTracks(QModelIndexList() << playlist.index(0, 0) << playlist.index(1, 0));
  ASSERT_EQ(2, playlist.queue()->rowCount());

  QWidget window;
  QVBoxLayout *layout = new QVBoxLayout(&window);
  QueueView *queue_view = new QueueView(&window);
  QTreeView *other_view = new QTreeView(&window);
  layout->addWidget(queue_view);
  layout->addWidget(other_view);
  // The same shortcut as the action in the main window.
  QAction *clear_playlist = new QAction(&window);
  clear_playlist->setShortcut(QKeySequence(u"Ctrl+K"_s));
  window.addAction(clear_playlist);
  int triggered = 0;
  QObject::connect(clear_playlist, &QAction::triggered, &window, [&triggered]() { ++triggered; });
  QMetaObject::invokeMethod(queue_view, "CurrentPlaylistChanged", Qt::DirectConnection, Q_ARG(Playlist*, &playlist));
  window.show();
  ASSERT_TRUE(QTest::qWaitForWindowActive(&window));

  QTreeView *queue_list = queue_view->findChild<QTreeView*>(u"list"_s);
  ASSERT_TRUE(queue_list);
  // The clear button is only enabled when the queue is updated after the playlist was set.
  queue_list->selectAll();
  ASSERT_TRUE(queue_view->findChild<QToolButton*>(u"clear"_s)->isEnabled());

  other_view->setFocus();
  ASSERT_TRUE(QTest::qWaitFor([other_view]() { return other_view->hasFocus(); }));
  QTest::keyClick(other_view, Qt::Key_K, Qt::ControlModifier);
  EXPECT_EQ(1, triggered);

  queue_list->setFocus();
  ASSERT_TRUE(QTest::qWaitFor([queue_list]() { return queue_list->hasFocus(); }));
  QTest::keyClick(queue_list, Qt::Key_K, Qt::ControlModifier);
  EXPECT_EQ(2, triggered);

  EXPECT_EQ(2, playlist.queue()->rowCount());

}

// Regression test: each time another playlist was shown, the selection models for the queue of the previous playlist were kept, and still followed all changes of that queue.
TEST(QueueViewTest, SwitchingPlaylistDeletesOldSelectionModels) {

  Playlist first_playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  Playlist second_playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 2);
  for (Playlist *playlist : {&first_playlist, &second_playlist}) {
    playlist->InsertSongs(SongList() << MakeSong(u"First"_s) << MakeSong(u"Second"_s));
    playlist->queue()->ToggleTracks(QModelIndexList() << playlist->index(0, 0) << playlist->index(1, 0));
    ASSERT_EQ(2, playlist->queue()->rowCount());
  }

  QueueView queue_view;
  QTreeView *queue_list = queue_view.findChild<QTreeView*>(u"list"_s);
  ASSERT_TRUE(queue_list);
  QToolButton *remove_button = queue_view.findChild<QToolButton*>(u"remove"_s);
  ASSERT_TRUE(remove_button);

  for (int i = 0; i < 3; ++i) {
    for (Playlist *playlist : {&first_playlist, &second_playlist}) {
      // The same playlist can be set again, which keeps the selection model.
      for (int j = 0; j < 2; ++j) {
        QMetaObject::invokeMethod(&queue_view, "CurrentPlaylistChanged", Qt::DirectConnection, Q_ARG(Playlist*, playlist));
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        EXPECT_EQ(QList<QItemSelectionModel*>() << queue_list->selectionModel(), queue_list->findChildren<QItemSelectionModel*>());
        EXPECT_EQ(queue_list->selectionModel(), queue_list->header()->selectionModel());
        EXPECT_EQ(playlist->queue(), queue_list->selectionModel()->model());
      }

      // The buttons still follow the selection.
      queue_list->setCurrentIndex(playlist->queue()->index(1, 0));
      queue_list->clearSelection();
      EXPECT_FALSE(remove_button->isEnabled());
      queue_list->selectAll();
      EXPECT_TRUE(remove_button->isEnabled());
    }
  }

}

// Regression test: the buttons were not updated when another playlist was shown, so the queue couldn't be cleared with the button when the queue of the previous playlist was empty.
TEST(QueueViewTest, ButtonsAreUpdatedWhenSwitchingPlaylist) {

  Playlist empty_playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 2);
  playlist.InsertSongs(SongList() << MakeSong(u"First"_s) << MakeSong(u"Second"_s) << MakeSong(u"Third"_s));
  playlist.queue()->ToggleTracks(QModelIndexList() << playlist.index(0, 0) << playlist.index(1, 0) << playlist.index(2, 0));
  ASSERT_EQ(3, playlist.queue()->rowCount());

  QueueView queue_view;
  QTreeView *queue_list = queue_view.findChild<QTreeView*>(u"list"_s);
  ASSERT_TRUE(queue_list);
  const auto show_playlist = [&queue_view](Playlist *new_playlist) {
    QMetaObject::invokeMethod(&queue_view, "CurrentPlaylistChanged", Qt::DirectConnection, Q_ARG(Playlist*, new_playlist));
  };
  const auto is_enabled = [&queue_view](const QString &name) {
    const QToolButton *button = queue_view.findChild<QToolButton*>(name);
    return button && button->isEnabled();
  };

  show_playlist(&empty_playlist);
  EXPECT_FALSE(is_enabled(u"clear"_s));

  show_playlist(&playlist);
  EXPECT_TRUE(is_enabled(u"clear"_s));
  EXPECT_FALSE(is_enabled(u"remove"_s));

  queue_list->setCurrentIndex(playlist.queue()->index(1, 0));
  EXPECT_TRUE(is_enabled(u"remove"_s));
  EXPECT_TRUE(is_enabled(u"move_up"_s));
  EXPECT_TRUE(is_enabled(u"move_down"_s));

  show_playlist(&empty_playlist);
  EXPECT_FALSE(is_enabled(u"clear"_s));
  EXPECT_FALSE(is_enabled(u"remove"_s));
  EXPECT_FALSE(is_enabled(u"move_up"_s));
  EXPECT_FALSE(is_enabled(u"move_down"_s));

}

// Regression test: the buttons were updated before the selection when songs were moved, so after deselecting a song in the selected range, they could be for the wrong rows.
TEST(QueueViewTest, ButtonsMatchSelectionAfterMoving) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeSong(u"1"_s) << MakeSong(u"2"_s) << MakeSong(u"3"_s) << MakeSong(u"4"_s) << MakeSong(u"5"_s));
  Queue *queue = playlist.queue();
  QModelIndexList indexes;
  for (int i = 0; i < 5; ++i) indexes << playlist.index(i, 0);
  queue->ToggleTracks(indexes);

  QueueView queue_view;
  QMetaObject::invokeMethod(&queue_view, "CurrentPlaylistChanged", Qt::DirectConnection, Q_ARG(Playlist*, &playlist));
  QItemSelectionModel *selection_model = queue_view.findChild<QTreeView*>(u"list"_s)->selectionModel();
  const QToolButton *move_up = queue_view.findChild<QToolButton*>(u"move_up"_s);
  const QToolButton *move_down = queue_view.findChild<QToolButton*>(u"move_down"_s);

  // All songs are selected, except for the second one.
  selection_model->select(QItemSelection(queue->index(0, 0), queue->index(4, 0)), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
  selection_model->select(queue->index(1, 0), QItemSelectionModel::Toggle | QItemSelectionModel::Rows);
  ASSERT_EQ(4, selection_model->selectedRows().count());

  // To the beginning of the queue.
  queue->Move(QList<int>() << 0 << 2 << 3 << 4, 0);
  ASSERT_FALSE(selection_model->isSelected(queue->index(4, 0)));
  EXPECT_FALSE(move_up->isEnabled());
  EXPECT_TRUE(move_down->isEnabled());

  // To the end of the queue.
  queue->Move(QList<int>() << 0 << 1 << 2 << 3, 5);
  ASSERT_FALSE(selection_model->isSelected(queue->index(0, 0)));
  EXPECT_TRUE(move_up->isEnabled());
  EXPECT_FALSE(move_down->isEnabled());

}

// Regression test: the buttons were updated each time songs next to each other were removed, which was slow when removing many songs which are not next to each other.
TEST(QueueViewTest, ButtonsAreUpdatedOnceWhenRemovingSongs) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  for (int i = 0; i < 7; ++i) songs << MakeSong(QString::number(i));
  playlist.InsertSongs(songs);
  Queue *queue = playlist.queue();
  QModelIndexList indexes;
  for (int i = 0; i < 7; ++i) indexes << playlist.index(i, 0);
  queue->ToggleTracks(indexes);

  QueueView queue_view;
  QMetaObject::invokeMethod(&queue_view, "CurrentPlaylistChanged", Qt::DirectConnection, Q_ARG(Playlist*, &playlist));
  QItemSelectionModel *selection_model = queue_view.findChild<QTreeView*>(u"list"_s)->selectionModel();
  QToolButton *move_down = queue_view.findChild<QToolButton*>(u"move_down"_s);
  QToolButton *remove = queue_view.findChild<QToolButton*>(u"remove"_s);

  // The last song is selected, so the songs can't be moved down, they could be after removing only the last song.
  for (int i = 0; i < 7; i += 2) selection_model->select(queue->index(i, 0), QItemSelectionModel::Select | QItemSelectionModel::Rows);
  ASSERT_FALSE(move_down->isEnabled());
  ASSERT_TRUE(remove->isEnabled());

  const EnabledChangeCounter move_down_changes(move_down);
  const EnabledChangeCounter remove_changes(remove);
  remove->click();
  EXPECT_EQ(3, queue->rowCount());
  EXPECT_FALSE(move_down->isEnabled());
  EXPECT_FALSE(remove->isEnabled());
  EXPECT_EQ(0, move_down_changes.count());
  EXPECT_EQ(1, remove_changes.count());

  // The buttons are also updated when the last song in the queue is played.
  const QToolButton *clear = queue_view.findChild<QToolButton*>(u"clear"_s);
  queue->TakeNext();
  queue->TakeNext();
  EXPECT_TRUE(clear->isEnabled());
  queue->TakeNext();
  EXPECT_FALSE(clear->isEnabled());

}

// Regression test: songs dragged in the queue were not accepted, because the playlist was asked instead of the queue, so the queue couldn't be reordered by dragging.
TEST(QueueViewTest, SongsCanBeReorderedByDragging) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeSong(u"1"_s) << MakeSong(u"2"_s) << MakeSong(u"3"_s) << MakeSong(u"4"_s));
  Queue *queue = playlist.queue();
  QModelIndexList indexes;
  for (int i = 0; i < 4; ++i) indexes << playlist.index(i, 0);
  queue->ToggleTracks(indexes);

  QueueView queue_view;
  QMetaObject::invokeMethod(&queue_view, "CurrentPlaylistChanged", Qt::DirectConnection, Q_ARG(Playlist*, &playlist));
  queue_view.resize(400, 400);
  queue_view.show();
  QTreeView *queue_list = queue_view.findChild<QTreeView*>(u"list"_s);

  // The event is only accepted if the songs can be dropped there, without that there is no drop.
  const auto drag = [queue_list](const QMimeData *data, const QPoint position) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    const QPointF pos = position;
#else
    const QPoint pos = position;
#endif
    QDragEnterEvent enter_event(pos, Qt::MoveAction, data, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(queue_list->viewport(), &enter_event);
    QDragMoveEvent move_event(pos, Qt::MoveAction, data, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(queue_list->viewport(), &move_event);
    if (!enter_event.isAccepted() || !move_event.isAccepted()) return false;
    QDropEvent drop_event(pos, Qt::MoveAction, data, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(queue_list->viewport(), &drop_event);
    return true;
  };
  const auto source_rows = [queue]() {
    QList<int> rows;
    for (int i = 0; i < queue->rowCount(); ++i) rows << queue->mapToSource(queue->index(i, 0)).row();
    return rows;
  };

  // The first song to between the third and the fourth.
  ScopedPtr<QMimeData> data(queue->mimeData(QModelIndexList() << queue->index(0, 0)));
  const QRect third_rect = queue_list->visualRect(queue->index(2, 0));
  EXPECT_TRUE(drag(&*data, QPoint(third_rect.center().x(), third_rect.bottom())));
  EXPECT_EQ(QList<int>() << 1 << 2 << 0 << 3, source_rows());

  // The first song to the empty area below the songs.
  data.reset(queue->mimeData(QModelIndexList() << queue->index(0, 0)));
  const QRect last_rect = queue_list->visualRect(queue->index(3, 0));
  EXPECT_TRUE(drag(&*data, QPoint(last_rect.center().x(), last_rect.bottom() + 20)));
  EXPECT_EQ(QList<int>() << 2 << 0 << 3 << 1, source_rows());

  // Songs from the playlist can still be dropped, other data can't.
  playlist.InsertSongs(SongList() << MakeSong(u"5"_s));
  data.reset(playlist.mimeData(QModelIndexList() << playlist.index(4, 0)));
  EXPECT_TRUE(drag(&*data, QPoint(last_rect.center().x(), last_rect.bottom() + 40)));
  EXPECT_EQ(QList<int>() << 2 << 0 << 3 << 1 << 4, source_rows());
  data.reset(new QMimeData);
  data->setText(u"text"_s);
  EXPECT_FALSE(drag(&*data, QPoint(last_rect.center().x(), last_rect.bottom())));

}

}  // namespace
