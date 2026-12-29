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

#include <QtGlobal>

#include <algorithm>
#include <atomic>

#ifdef Q_OS_WIN
#  include <fcntl.h>
#  include <io.h>
#endif

#include <QCoreApplication>
#include <QObject>
#include <QThread>
#include <QString>
#include <QStringList>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QTemporaryDir>
#include <QEventLoop>
#include <QTimer>
#include <QTest>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "core/taskmanager.h"
#include "core/deletefiles.h"
#include "core/filesystemmusicstorage.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

// clazy:excludeall=non-pod-global-static,returning-void-expression

namespace {

// DeleteFiles deletes itself in the original thread when it finished, and its thread is deleted when the thread finished.
// The deletion can't be timed, so it's repeated, the thread being deleted while it's still running aborts.
TEST(DeleteFilesTest, DeletesItselfAndThreadWhenFinished) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  SharedPtr<TaskManager> task_manager = make_shared<TaskManager>();
  SharedPtr<MusicStorage> storage = make_shared<FilesystemMusicStorage>(Song::Source::Collection, temp_dir.path());

  for (int i = 0; i < 100; ++i) {

    const QString filename = temp_dir.filePath(u"%1.flac"_s.arg(i));
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.close();

    DeleteFiles *delete_files = new DeleteFiles(task_manager, storage, false);

    std::atomic<bool> thread_finished = false;
    bool thread_finished_before_deleted = false;
    bool thread_deleted = false;
    bool delete_files_deleted = false;

    QEventLoop loop;
    const auto quit_when_deleted = [&loop, &thread_deleted, &delete_files_deleted]() {
      if (thread_deleted && delete_files_deleted) loop.quit();
    };

    // Finished is emitted in the thread of DeleteFiles, before it finishes.
    QObject::connect(delete_files, &DeleteFiles::Finished, delete_files, [&]() {
      QThread *thread = QThread::currentThread();
      QObject::connect(thread, &QThread::finished, thread, [&thread_finished]() { thread_finished = true; }, Qt::DirectConnection);
      QObject::connect(thread, &QObject::destroyed, &loop, [&]() {
        thread_finished_before_deleted = thread_finished;
        thread_deleted = true;
        quit_when_deleted();
      }, Qt::DirectConnection);
    }, Qt::DirectConnection);
    QObject::connect(delete_files, &QObject::destroyed, &loop, [&]() {
      delete_files_deleted = true;
      quit_when_deleted();
    });

    delete_files->Start(QStringList() << filename);

    QTimer::singleShot(5000, &loop, &QEventLoop::quit);
    loop.exec();

    ASSERT_TRUE(delete_files_deleted);
    ASSERT_TRUE(thread_deleted);
    EXPECT_TRUE(thread_finished_before_deleted);
    EXPECT_FALSE(QFileInfo::exists(filename));

  }

}

// Takes some time to delete each file, and counts the deleted files.
class SlowMusicStorage : public FilesystemMusicStorage {
 public:
  explicit SlowMusicStorage(const QString &root) : FilesystemMusicStorage(Song::Source::Collection, root) {}

  bool DeleteFromStorage(const DeleteJob &job) override {

    Q_UNUSED(job)

    QThread::msleep(10);
    ++deleted;
    return true;

  }

  bool FinishDelete(const bool success, QString &error_text) override {

    Q_UNUSED(success)
    Q_UNUSED(error_text)

    finished = true;
    return true;

  }

  std::atomic<int> deleted = 0;
  std::atomic<bool> finished = false;
};

// Regression test: the thread was still deleting files while the application was destroyed, and deleting from a device wasn't finished, which writes the database of an iPod.
TEST(DeleteFilesTest, StopsAndFinishesWhenQuitting) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  constexpr int kFiles = 200;
  QStringList filenames;
  for (int i = 0; i < kFiles; ++i) {
    filenames << temp_dir.filePath(u"%1.flac"_s.arg(i));
  }

  SharedPtr<TaskManager> task_manager = make_shared<TaskManager>();
  SharedPtr<SlowMusicStorage> storage = make_shared<SlowMusicStorage>(temp_dir.path());

  DeleteFiles *delete_files = new DeleteFiles(task_manager, storage, false);
  bool delete_files_deleted = false;
  QObject::connect(delete_files, &QObject::destroyed, QCoreApplication::instance(), [&delete_files_deleted]() { delete_files_deleted = true; });
  delete_files->Start(filenames);

  QTimer timer;
  QObject::connect(&timer, &QTimer::timeout, &timer, [&storage]() {
    if (storage->deleted > 0) QCoreApplication::quit();
  });
  timer.start(1);
  QCoreApplication::exec();
  timer.stop();

  EXPECT_TRUE(storage->finished);
  EXPECT_GT(storage->deleted, 0);
  EXPECT_LT(storage->deleted, kFiles);
  EXPECT_TRUE(task_manager->GetTasks().isEmpty());

  // Nothing is left running for the other tests.
  ASSERT_TRUE(QTest::qWaitFor([&delete_files_deleted]() { return delete_files_deleted; }, 10000));

}

// Doesn't delete anything, and saves how much the stack grew between the files.
class StackMusicStorage : public FilesystemMusicStorage {
 public:
  explicit StackMusicStorage(const QString &root) : FilesystemMusicStorage(Song::Source::Collection, root) {}

  bool DeleteFromStorage(const DeleteJob &job) override {

    Q_UNUSED(job)

    const char local = 0;
    const quintptr address = reinterpret_cast<quintptr>(&local);
    lowest_address = deleted == 0 ? address : std::min(lowest_address, address);
    highest_address = std::max(highest_address, address);
    ++deleted;
    return true;

  }

  int deleted = 0;
  quintptr lowest_address = 0;
  quintptr highest_address = 0;
};

// Regression test: each batch of files was deleted by a call from the previous batch, so the stack overflowed with a large number of files.
TEST(DeleteFilesTest, StackDoesNotGrowWithNumberOfFiles) {

  constexpr int kFiles = 10000;
  SongList songs;
  songs.reserve(kFiles);
  for (int i = 0; i < kFiles; ++i) {
    songs << Song(Song::Source::Collection);
  }

  SharedPtr<TaskManager> task_manager = make_shared<TaskManager>();
  SharedPtr<StackMusicStorage> storage = make_shared<StackMusicStorage>(QString());

  DeleteFiles *delete_files = new DeleteFiles(task_manager, storage, false);
  bool delete_files_deleted = false;
  QObject::connect(delete_files, &QObject::destroyed, QCoreApplication::instance(), [&delete_files_deleted]() { delete_files_deleted = true; });
  delete_files->Start(songs);
  ASSERT_TRUE(QTest::qWaitFor([&delete_files_deleted]() { return delete_files_deleted; }, 10000));

  EXPECT_EQ(kFiles, storage->deleted);
  // The first batch is called from another function than the others, so there is a small difference.
  EXPECT_LT(storage->highest_address - storage->lowest_address, 16384U);

}

#ifdef Q_OS_WIN
// Regression test: on Windows, the file of the song playing could not be deleted, since the engine closes it a while after playback was stopped.
TEST(DeleteFilesTest, WaitsForOpenFile) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  const QString filename = temp_dir.filePath(u"song.flac"_s);
  QFile file(filename);
  ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  file.close();

  SharedPtr<TaskManager> task_manager = make_shared<TaskManager>();
  SharedPtr<MusicStorage> storage = make_shared<FilesystemMusicStorage>(Song::Source::Collection, temp_dir.path());

  // Opened the same way as GStreamer does it, the file can't be deleted while it's open.
  const int fd = _wopen(reinterpret_cast<const wchar_t*>(filename.utf16()), _O_RDONLY | _O_BINARY);
  ASSERT_NE(-1, fd);
  EXPECT_FALSE(QFile::remove(filename));

  DeleteFiles *delete_files = new DeleteFiles(task_manager, storage, false);
  bool delete_files_deleted = false;
  SongList songs_with_errors;
  QObject::connect(delete_files, &DeleteFiles::Finished, QCoreApplication::instance(), [&songs_with_errors](const SongList &songs) { songs_with_errors = songs; });
  QObject::connect(delete_files, &QObject::destroyed, QCoreApplication::instance(), [&delete_files_deleted]() { delete_files_deleted = true; });
  delete_files->Start(QStringList() << filename);

  QTest::qWait(500);
  EXPECT_FALSE(delete_files_deleted);
  EXPECT_TRUE(QFileInfo::exists(filename));
  _close(fd);

  ASSERT_TRUE(QTest::qWaitFor([&delete_files_deleted]() { return delete_files_deleted; }, 10000));
  EXPECT_TRUE(songs_with_errors.isEmpty());
  EXPECT_FALSE(QFileInfo::exists(filename));

}
#endif

}  // namespace
