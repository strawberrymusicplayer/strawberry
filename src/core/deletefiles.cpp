/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2012, David Sansome <me@davidsansome.com>
 * Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <algorithm>

#include <QtGlobal>
#include <QCoreApplication>
#include <QThread>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QMetaObject>

#include "includes/shared_ptr.h"
#include "taskmanager.h"
#include "song.h"
#include "deletefiles.h"
#include "musicstorage.h"

namespace {
constexpr int kBatchSize = 50;
// Longer than the longest fadeout, the file of a stopped song is open until it's faded out.
constexpr qint64 kWaitForOpenFilesMsec = 15000;
}

DeleteFiles::DeleteFiles(SharedPtr<TaskManager> task_manager, SharedPtr<MusicStorage> storage, const bool use_trash, QObject *parent)
    : QObject(parent),
      thread_(nullptr),
      task_manager_(task_manager),
      storage_(storage),
      use_trash_(use_trash),
      started_(false),
      task_id_(0),
      progress_(0) {
  original_thread_ = thread();
}

DeleteFiles::~DeleteFiles() = default;

void DeleteFiles::Start(const SongList &songs) {

  if (thread_) return;

  songs_ = songs;

  task_id_ = task_manager_->StartTask(tr("Deleting files"));
  task_manager_->SetTaskBlocksCollectionScans(task_id_);

  // The thread has no parent, it's deleted in the original thread when it finished, since this can be deleted before the thread finished.
  thread_ = new QThread;
  QObject::connect(thread_, &QThread::started, this, &DeleteFiles::ProcessSomeFiles);
  QObject::connect(thread_, &QThread::finished, thread_, &QThread::deleteLater);
  // This is deleted when the thread finished, not when processing finished, since the thread still uses this when the slot processing the files returns, deleting it in the original thread before that crashes.
  QObject::connect(thread_, &QThread::finished, this, &QObject::deleteLater);
  // Stop after the current file when the application quits, and wait until deleting was finished, since the thread can't keep running while the application is destroyed.
  QObject::connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, thread_, [thread = thread_]() {
    thread->requestInterruption();
    thread->wait();
  });

  moveToThread(thread_);
  thread_->start();

}

void DeleteFiles::Start(const QStringList &filenames) {

  SongList songs;
  songs.reserve(filenames.count());
  for (const QString &filename : filenames) {
    Song song;
    song.set_url(QUrl::fromLocalFile(filename));
    songs << song;
  }

  Start(songs);

}

void DeleteFiles::ProcessSomeFiles() {

  if (!started_) {
    storage_->StartDelete();
    // The time is shared by all files, so files open in another program are not waited for one by one.
    wait_deadline_.setRemainingTime(kWaitForOpenFilesMsec);
    started_ = true;
  }

  // None left, or the application is quitting?
  if (progress_ >= songs_.count() || QThread::currentThread()->isInterruptionRequested()) {
    task_manager_->SetTaskProgress(task_id_, static_cast<quint64>(progress_), static_cast<quint64>(songs_.count()));

    // Finishing can fail when all files were deleted, for example when writing the device database fails.
    QString error_text;
    QStringList log;
    if (!storage_->FinishDelete(songs_with_errors_.isEmpty(), error_text) && !error_text.isEmpty()) {
      log << error_text;
    }

    task_manager_->SetTaskFinished(task_id_);

    Q_EMIT Finished(songs_with_errors_, log);

    // Stop this thread, then move back to the original thread, this is deleted there when the thread finished.
    thread_->quit();
    thread_ = nullptr;
    moveToThread(original_thread_);
    return;
  }

  // We process files in batches so we can be cancelled part-way through.

  const qint64 n = std::min(static_cast<qint64>(songs_.count()), static_cast<qint64>(progress_ + kBatchSize));
  for (; progress_ < n && !QThread::currentThread()->isInterruptionRequested(); ++progress_) {
    task_manager_->SetTaskProgress(task_id_, static_cast<quint64>(progress_), static_cast<quint64>(songs_.count()));

    const Song song = songs_.value(progress_);

    MusicStorage::DeleteJob job;
    job.metadata_ = song;
    job.use_trash_ = use_trash_;
    job.wait_deadline_ = wait_deadline_;

    if (!storage_->DeleteFromStorage(job)) {
      songs_with_errors_ << song;
    }
  }

  // Queued, otherwise it's called directly, and each batch uses more of the stack, which overflows with a large number of files.
  QMetaObject::invokeMethod(this, &DeleteFiles::ProcessSomeFiles, Qt::QueuedConnection);

}
