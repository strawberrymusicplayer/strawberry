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

#include <thread>
#include <atomic>
#include <chrono>

#include "gtest_include.h"

#include <QString>
#include <QStringList>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QElapsedTimer>
#include <QScopeGuard>
#include <QCoreApplication>
#include <QUrl>
#include <QVariant>
#include <QComboBox>
#include <QTextEdit>
#include <QListWidget>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QStandardItem>
#include <QWidget>
#include <QApplication>
#include <QMessageBox>
#include <QDialogButtonBox>
#include <QPushButton>
#include <QTest>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "core/taskmanager.h"
#include "core/musicstorage.h"
#include "core/filesystemmusicstorage.h"
#include "settings/settings.h"
#include "utilities/screenutils.h"
#include "tagger/taggerclient.h"
#include "organize/organizedialog.h"

#ifdef Q_OS_UNIX
#  include <sys/stat.h>
#  include <fcntl.h>
#  include <unistd.h>
#endif

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

// clazy:excludeall=non-pod-global-static

namespace {

// Deleting the dialog while the songs are loaded in the background, for example when quitting, stops loading them, and waits for it to stop.
// The second and third files are locked by the tagger, so reading them waits for the locks.
// The second file is unlocked shortly after the dialog is deleted, the third file is only unlocked after a long time, so reading the remaining files after the dialog is deleted makes deleting it take much longer, without depending on how fast the files are read.
TEST(OrganizeDialogTest, DeletingWhileLoadingStopsLoading) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  QStringList filenames;
  for (int i = 0; i < 3; ++i) {
    const QString filename = temp_dir.filePath(QStringLiteral("%1.mp3").arg(i));
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
    filenames << filename;
  }

  SharedPtr<TaggerClient> tagger_client = make_shared<TaggerClient>();

  // The files are locked by writing them, the song is not written, since it's not got.
  static constexpr qint64 kRemainingLockMsec = 5000;
  std::atomic<bool> second_locked = false;
  std::atomic<bool> remaining_locked = false;
  std::atomic<bool> unlock_second = false;
  std::atomic<bool> done = false;
  std::thread second_lock_thread([&tagger_client, &filenames, &second_locked, &unlock_second, &done]() {
    tagger_client->WriteFileBlocking(filenames.at(1), [&second_locked, &unlock_second, &done](Song &song) {
      Q_UNUSED(song)
      second_locked = true;
      while (!unlock_second && !done) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      return false;
    }, SaveTagsOption::Tags);
  });
  std::thread remaining_lock_thread([&tagger_client, &filenames, &remaining_locked, &done]() {
    tagger_client->WriteFileBlocking(filenames.at(2), [&remaining_locked, &done](Song &song) {
      Q_UNUSED(song)
      remaining_locked = true;
      QElapsedTimer timer;
      timer.start();
      while (!done && timer.elapsed() < kRemainingLockMsec) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      return false;
    }, SaveTagsOption::Tags);
  });
  const auto finish_lock_threads = qScopeGuard([&second_lock_thread, &remaining_lock_thread, &done]() {
    done = true;
    second_lock_thread.join();
    remaining_lock_thread.join();
  });

  QElapsedTimer timer_locked;
  timer_locked.start();
  while ((!second_locked || !remaining_locked) && timer_locked.elapsed() < 10000) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ASSERT_TRUE(second_locked);
  ASSERT_TRUE(remaining_locked);

  ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(10000));
  OrganizeDialog *dialog = new OrganizeDialog(make_shared<TaskManager>(), tagger_client);
  ASSERT_TRUE(dialog->SetFilenames(filenames));

  // The second file is unlocked while the dialog is deleted, so the file which is read when it's deleted can be read.
  std::thread unlock_thread([&unlock_second]() {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    unlock_second = true;
  });
  QElapsedTimer timer_delete;
  timer_delete.start();
  delete dialog;
  const qint64 delete_msec = timer_delete.elapsed();
  unlock_thread.join();

  // Only the file being read when it was deleted is read, not the third file, which is still locked.
  EXPECT_LT(delete_msec, kRemainingLockMsec / 2);
  // The pool thread can still finish its own bookkeeping after the loading finished.
  EXPECT_TRUE(QThreadPool::globalInstance()->waitForDone(10000));

}

#ifdef Q_OS_UNIX
// Deleting the dialog while a file is being read waits for the read to finish, and the remaining files are not read.
// The first file is a FIFO, reading it blocks until it's opened for writing, which only succeeds when it's opened for reading, so the dialog is deleted while the file is read.
TEST(OrganizeDialogTest, DeletingWhileReadingWaitsForRead) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  // The first file is a FIFO which is read while deleting the dialog.
  // The second file is a FIFO which blocks reading it for a long time, so reading the remaining files after the dialog is deleted makes deleting the dialog take much longer, without depending on how fast the files are read.
  const QString fifo_filename = temp_dir.filePath(u"0.mp3"_s);
  const QString remaining_fifo_filename = temp_dir.filePath(u"1.mp3"_s);
  ASSERT_EQ(0, ::mkfifo(QFile::encodeName(fifo_filename).constData(), 0600));
  ASSERT_EQ(0, ::mkfifo(QFile::encodeName(remaining_fifo_filename).constData(), 0600));
  const QString filename = temp_dir.filePath(u"2.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  const QStringList filenames = QStringList() << fifo_filename << remaining_fifo_filename << filename;

  // Unblock reading the second FIFO after a long time, or when the test is done, so the test doesn't wait forever when it is read.
  static constexpr qint64 kRemainingReadMsec = 5000;
  std::atomic<bool> done = false;
  std::thread remaining_fifo_thread([&remaining_fifo_filename, &done]() {
    QElapsedTimer timer;
    timer.start();
    while (!done && timer.elapsed() < kRemainingReadMsec) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    while (!done) {
      const int fd = ::open(QFile::encodeName(remaining_fifo_filename).constData(), O_WRONLY | O_NONBLOCK);
      if (fd != -1) ::close(fd);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  });
  const auto finish_remaining_fifo_thread = qScopeGuard([&remaining_fifo_thread, &done]() {
    done = true;
    remaining_fifo_thread.join();
  });

  SharedPtr<TaggerClient> tagger_client = make_shared<TaggerClient>();
  ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(10000));
  OrganizeDialog *dialog = new OrganizeDialog(make_shared<TaskManager>(), tagger_client);
  ASSERT_TRUE(dialog->SetFilenames(filenames));

  // Wait until the FIFO is being read.
  int fifo_fd = -1;
  QElapsedTimer timer_open;
  timer_open.start();
  while (fifo_fd == -1 && timer_open.elapsed() < 10000) {
    fifo_fd = ::open(QFile::encodeName(fifo_filename).constData(), O_WRONLY | O_NONBLOCK);
    if (fifo_fd == -1) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  // When the FIFO is not read, it's still opened and closed while deleting the dialog, so the FIFO doesn't block the dialog's background read when the read starts later, and the test fails without waiting forever.
  if (fifo_fd == -1) {
    std::atomic<bool> deleted = false;
    std::thread unblock_thread([&fifo_filename, &deleted]() {
      while (!deleted) {
        const int fd = ::open(QFile::encodeName(fifo_filename).constData(), O_WRONLY | O_NONBLOCK);
        if (fd != -1) ::close(fd);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    });
    delete dialog;
    deleted = true;
    unblock_thread.join();
    FAIL() << "The FIFO was not read.";
  }

  // The read finishes when the FIFO is closed.
  static constexpr qint64 kReadMsec = 500;
  std::thread close_thread([fifo_fd]() {
    std::this_thread::sleep_for(std::chrono::milliseconds(kReadMsec));
    ::close(fifo_fd);
  });

  QElapsedTimer timer_delete;
  timer_delete.start();
  delete dialog;
  const qint64 delete_msec = timer_delete.elapsed();
  close_thread.join();

  EXPECT_GE(delete_msec, kReadMsec - 50);
  // Reading the second FIFO would make it take at least kReadMsec + kRemainingReadMsec.
  EXPECT_LT(delete_msec, kReadMsec + (kRemainingReadMsec / 2));
  EXPECT_TRUE(QThreadPool::globalInstance()->waitForDone(10000));

}
#endif

// Songs are loaded for the files in the background, when other songs are set while loading, the loaded songs must not replace them.
class OrganizeDialogLoadTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(temp_dir_.isValid());
    ASSERT_TRUE(QDir().mkpath(temp_dir_.filePath(u"collection"_s)));
    tagger_client_ = make_shared<TaggerClient>();
    dialog_ = new OrganizeDialog(make_shared<TaskManager>(), tagger_client_);
    QStandardItem *item = new QStandardItem(u"Collection"_s);
    item->setData(QVariant::fromValue(SharedPtr<MusicStorage>(make_shared<FilesystemMusicStorage>(Song::Source::Collection, temp_dir_.filePath(u"collection"_s)))), MusicStorage::Role_Storage);
    destination_model_.appendRow(item);
    dialog_->SetDestinationModel(&destination_model_);
    QTextEdit *naming = dialog_->findChild<QTextEdit*>(u"naming"_s);
    ASSERT_TRUE(naming);
    naming->setPlainText(u"%title.%extension"_s);
    preview_ = dialog_->findChild<QListWidget*>(u"preview"_s);
    preview_stack_ = dialog_->findChild<QStackedWidget*>(u"preview_stack"_s);
    ASSERT_TRUE(preview_);
    ASSERT_TRUE(preview_stack_);
  }

  void TearDown() override {
    delete dialog_;
  }

  // Many files, so loading them takes much longer than loading the other songs.
  QStringList CreateFiles(const QString &name, const int count) {
    QStringList filenames;
    for (int i = 0; i < count; ++i) {
      const QString filename = temp_dir_.filePath(QStringLiteral("%1-%2.mp3").arg(name).arg(i));
      if (!QFile::copy(u":/audio/strawberry.mp3"_s, filename) || !QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner)) return QStringList();
      Song song(Song::Source::LocalFile);
      if (!tagger_client_->ReadFileBlocking(filename, song).success()) return QStringList();
      song.set_title(QStringLiteral("%1 %2").arg(name).arg(i));
      if (!tagger_client_->WriteFileBlocking(filename, song, TaggerClient::SaveOption::Tags, SaveTagCoverData()).success()) return QStringList();
      filenames << filename;
    }
    return filenames;
  }

  // Waits for all the songs to be loaded, and their results to be received.
  static void WaitForLoading() {
    QThreadPool::globalInstance()->waitForDone(30000);
    for (int i = 0; i < 10; ++i) QCoreApplication::processEvents();
  }

  QStringList PreviewFilenames() const {
    QStringList filenames;
    for (int i = 0; i < preview_->count(); ++i) {
      filenames << QFileInfo(preview_->item(i)->text()).fileName();
    }
    return filenames;
  }

  QTemporaryDir temp_dir_;
  SharedPtr<TaggerClient> tagger_client_;
  QStandardItemModel destination_model_;
  OrganizeDialog *dialog_ = nullptr;
  QListWidget *preview_ = nullptr;
  QStackedWidget *preview_stack_ = nullptr;
};

TEST_F(OrganizeDialogLoadTest, FilesSetWhileLoadingReplaceLoadingFiles) {

  const QStringList files_a = CreateFiles(u"A"_s, 2000);
  ASSERT_EQ(2000, files_a.count());
  const QStringList files_b = CreateFiles(u"B"_s, 1);
  ASSERT_EQ(1, files_b.count());

  ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(10000));
  dialog_->SetFilenames(files_a);
  dialog_->SetFilenames(files_b);
  WaitForLoading();

  EXPECT_EQ(QStringList() << u"B 0.mp3"_s, PreviewFilenames());
  EXPECT_EQ(u"preview_page"_s, preview_stack_->currentWidget()->objectName());

}

TEST_F(OrganizeDialogLoadTest, SongsSetWhileLoadingReplaceLoadingFiles) {

  const QStringList files_a = CreateFiles(u"A"_s, 2000);
  ASSERT_EQ(2000, files_a.count());
  const QStringList files_b = CreateFiles(u"B"_s, 1);
  ASSERT_EQ(1, files_b.count());
  Song song_b(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(files_b.first(), song_b).success());

  ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(10000));
  dialog_->SetFilenames(files_a);
  dialog_->SetSongs(SongList() << song_b);
  EXPECT_EQ(QStringList() << u"B 0.mp3"_s, PreviewFilenames());
  WaitForLoading();

  EXPECT_EQ(QStringList() << u"B 0.mp3"_s, PreviewFilenames());
  EXPECT_EQ(u"preview_page"_s, preview_stack_->currentWidget()->objectName());

}

// Regression test: the songs of the files are loaded after the dialog was shown, and SetFilenames() always returned true, so when none of the files could be loaded, an empty dialog was shown instead of a warning.
TEST_F(OrganizeDialogLoadTest, DialogIsClosedWhenNoSongsAreLoaded) {

  // A file which doesn't exist any more can't be read.
  const QString filename = temp_dir_.filePath(u"missing.mp3"_s);

  ASSERT_TRUE(dialog_->SetFilenames(QStringList() << filename));
  dialog_->show();
  WaitForLoading();

  EXPECT_FALSE(dialog_->isVisible());
  QMessageBox *messagebox = dialog_->findChild<QMessageBox*>();
  ASSERT_TRUE(messagebox);
  EXPECT_TRUE(messagebox->isVisible());
  EXPECT_EQ(QMessageBox::Warning, messagebox->icon());
  messagebox->close();

}

// Without files, SetUrls() and SetFilenames() return false right away, so the dialog is not shown.
TEST_F(OrganizeDialogLoadTest, NoFilesReturnsFalse) {

  EXPECT_FALSE(dialog_->SetUrls(QList<QUrl>() << QUrl(u"https://example.com/song.mp3"_s)));
  EXPECT_FALSE(dialog_->SetFilenames(QStringList()));

}

// Regression test: the copy to device dialog saved its size when OK or Cancel was clicked, only closing it didn't, so the dialog for organizing the collection got the size of the dialog for devices.
TEST(OrganizeDialogTest, DeviceDialogDoesNotSaveGeometry) {

  Settings().remove(u"OrganizeDialog/geometry"_s);

  QWidget parentwindow;
  QStandardItemModel destination_model;
  SharedPtr<TaggerClient> tagger_client = make_shared<TaggerClient>();
  OrganizeDialog dialog(make_shared<TaskManager>(), tagger_client, nullptr, &parentwindow);
  dialog.SetDestinationModel(&destination_model, true);

  dialog.reject();
  EXPECT_FALSE(Settings().contains(u"OrganizeDialog/geometry"_s));

  dialog.close();
  EXPECT_FALSE(Settings().contains(u"OrganizeDialog/geometry"_s));

  // The dialog for organizing the collection still saves it.
  OrganizeDialog collection_dialog(make_shared<TaskManager>(), tagger_client, nullptr, &parentwindow);
  collection_dialog.SetDestinationModel(&destination_model, false);
  collection_dialog.reject();
  EXPECT_TRUE(Settings().contains(u"OrganizeDialog/geometry"_s));

}

// Regression test: the settings were loaded again when the dialog was restored after it was minimized, and with Qt 6.8 to 6.10 also when it was opened again while it was open (QTBUG-139291), so changed options were lost.
TEST(OrganizeDialogTest, ChangedOptionsAreKeptWhileOpen) {

  QWidget parentwindow;
  parentwindow.show();
  QStandardItemModel destination_model;
  destination_model.appendRow(new QStandardItem(u"First"_s));
  destination_model.appendRow(new QStandardItem(u"Second"_s));
  SharedPtr<TaggerClient> tagger_client = make_shared<TaggerClient>();
  OrganizeDialog dialog(make_shared<TaskManager>(), tagger_client, nullptr, &parentwindow);
  dialog.SetDestinationModel(&destination_model);
  Utilities::ShowAndActivateWindow(&dialog);
  ASSERT_TRUE(QTest::qWaitForWindowActive(&dialog));

  QTextEdit *naming = dialog.findChild<QTextEdit*>(u"naming"_s);
  QComboBox *destination = dialog.findChild<QComboBox*>(u"destination"_s);
  ASSERT_NE(nullptr, naming);
  ASSERT_NE(nullptr, destination);
  const QString saved_naming = naming->toPlainText();
  const QString changed_naming = u"%artist/%title.%extension"_s;
  ASSERT_NE(saved_naming, changed_naming);
  naming->setPlainText(changed_naming);
  destination->setCurrentIndex(1);

  for (const bool minimized : {false, true}) {
    SCOPED_TRACE(minimized);
    if (minimized) dialog.setWindowState(dialog.windowState() | Qt::WindowMinimized);
    QCoreApplication::processEvents();
    ASSERT_EQ(minimized, dialog.isMinimized());

    // Like when other songs are organized.
    dialog.SetDestinationModel(&destination_model);
    Utilities::ShowAndActivateWindow(&dialog);
    QCoreApplication::processEvents();
    EXPECT_FALSE(dialog.isMinimized());
    EXPECT_EQ(changed_naming, naming->toPlainText());
    EXPECT_EQ(1, destination->currentIndex());
  }

  // The saved settings are loaded when the dialog is opened after it was closed.
  dialog.close();
  Utilities::ShowAndActivateWindow(&dialog);
  EXPECT_EQ(saved_naming, naming->toPlainText());
  dialog.close();
  Settings().remove(u"OrganizeDialog/geometry"_s);

}

// Regression test: OK could be clicked without a destination, like when the only device was unplugged, and did nothing.
TEST_F(OrganizeDialogLoadTest, OkIsDisabledWithoutDestination) {

  QDialogButtonBox *button_box = dialog_->findChild<QDialogButtonBox*>(u"button_box"_s);
  ASSERT_TRUE(button_box);
  const QPushButton *ok_button = button_box->button(QDialogButtonBox::Ok);
  ASSERT_TRUE(ok_button);

  const QStringList filenames = CreateFiles(u"song"_s, 1);
  ASSERT_EQ(1, filenames.count());
  ASSERT_TRUE(dialog_->SetFilenames(filenames));
  WaitForLoading();
  EXPECT_TRUE(ok_button->isEnabled());

  const QList<QStandardItem*> destination = destination_model_.takeRow(0);
  EXPECT_FALSE(ok_button->isEnabled());

  destination_model_.appendRow(destination);
  EXPECT_TRUE(ok_button->isEnabled());

}

// Regression test: Copy to collection, Move to collection and organizing from a device showed an empty dialog when none of the songs could be organized, and organizing the collection showed the warning for copying to a device.
TEST(OrganizeDialogTest, NoSongsWarningIsForDestination) {

  QWidget parentwindow;
  QStandardItemModel destination_model;
  SharedPtr<TaggerClient> tagger_client = make_shared<TaggerClient>();
  OrganizeDialog dialog(make_shared<TaskManager>(), tagger_client, nullptr, &parentwindow);

  // Like Copy to collection with only streams, there are no files.
  dialog.SetDestinationModel(&destination_model, false);
  ASSERT_FALSE(dialog.SetUrls(QList<QUrl>() << QUrl(u"https://example.com/song.mp3"_s)));
  dialog.ShowNoSongsWarning();
  QMessageBox *messagebox = parentwindow.findChild<QMessageBox*>();
  ASSERT_TRUE(messagebox);
  EXPECT_FALSE(dialog.isVisible());
  EXPECT_TRUE(messagebox->isVisible());
  EXPECT_EQ(QMessageBox::Warning, messagebox->icon());
  EXPECT_EQ(u"None of the selected songs were suitable for organizing"_s, messagebox->text());
  delete messagebox;

  dialog.SetDestinationModel(&destination_model, true);
  ASSERT_FALSE(dialog.SetSongs(SongList()));
  dialog.ShowNoSongsWarning();
  messagebox = parentwindow.findChild<QMessageBox*>();
  ASSERT_TRUE(messagebox);
  EXPECT_EQ(u"None of the selected songs were suitable for copying to a device"_s, messagebox->text());
  delete messagebox;

}

}  // namespace
