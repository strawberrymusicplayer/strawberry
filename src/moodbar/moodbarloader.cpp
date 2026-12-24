/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2012, David Sansome <me@davidsansome.com>
 * Copyright 2019-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include "moodbarloader.h"

#include <algorithm>
#include <memory>
#include <chrono>

#include <QtGlobal>
#include <QObject>
#include <QThread>
#include <QCoreApplication>
#include <QIODevice>
#include <QDir>
#include <QFile>
#include <QSaveFile>
#include <QFileInfo>
#include <QAbstractNetworkCache>
#include <QNetworkDiskCache>
#include <QByteArray>
#include <QString>
#include <QUrl>
#include <QSettings>

#include "includes/scoped_ptr.h"
#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/song.h"
#include "core/standardpaths.h"
#include "core/settings.h"

#include "moodbarpipeline.h"

#include "constants/moodbarsettings.h"

using namespace std::chrono_literals;
using namespace Qt::Literals::StringLiterals;
using std::make_shared;

#ifdef Q_OS_WIN32
#  include <windows.h>
#endif

MoodbarLoader::MoodbarLoader(QObject *parent)
    : QObject(parent),
      cache_(new QNetworkDiskCache(this)),
      thread_(new QThread(this)),
      kMaxActiveRequests(std::max(1, QThread::idealThreadCount() / 2)),
      save_(false) {

  setObjectName(QLatin1String(QObject::metaObject()->className()));
  thread_->setObjectName(objectName());

  cache_->setCacheDirectory(StandardPaths::WritableLocation(StandardPaths::StandardLocation::CacheLocation) + u"/moodbar"_s);
  cache_->setMaximumCacheSize(60LL * 1024LL * 1024LL);  // 60MB - enough for 20,000 moodbars

  ReloadSettings();

}

MoodbarLoader::~MoodbarLoader() {

  // Stop queuing new work, then tear down any in-flight pipeline on the worker thread (where its GStreamer objects live) before stopping that thread.
  // quit() alone only ends the event loop and does not interrupt a running decode, and releasing the pipeline shared pointers here (on the GUI thread) would run the GStreamer teardown on the wrong thread.
  // A BlockingQueued call to Shutdown() drains each decode on its own thread; the worker event loop is free between Start() returning and Finish() being posted, so this does not deadlock.
  queued_requests_.clear();
  if (thread_->isRunning()) {
    const QList<MoodbarPipelinePtr> pipelines = requests_.values();
    for (const MoodbarPipelinePtr &pipeline : pipelines) {
      QMetaObject::invokeMethod(&*pipeline, "Shutdown", Qt::BlockingQueuedConnection);
    }
  }

  thread_->quit();
  thread_->wait();

  // The thread is stopped; the pipelines are torn down.
  // Drop the remaining references now that no events can target them.
  requests_.clear();
  active_requests_.clear();

}

void MoodbarLoader::ReloadSettings() {

  Settings s;
  s.beginGroup(MoodbarSettings::kSettingsGroup);
  save_ = s.value(MoodbarSettings::kSave, MoodbarSettings::kDefaultSave).toBool();
  s.endGroup();

  MaybeTakeNextRequest();

  Q_EMIT SettingsReloaded();

}

QStringList MoodbarLoader::MoodFilenames(const QString &song_filename) {

  const QFileInfo file_info(song_filename);
  const QString dir_path(file_info.dir().path());
  const QString mood_filename = file_info.completeBaseName() + u".mood"_s;

  return QStringList() << dir_path + u"/."_s + mood_filename << dir_path + QLatin1Char('/') + mood_filename;

}

QUrl MoodbarLoader::CacheUrlEntry(const QString &filename) {

  return QUrl(QString::fromLatin1(QUrl::toPercentEncoding(filename)));

}

MoodbarLoader::LoadResult MoodbarLoader::Load(const QUrl &url, const bool has_cue) {

  if (!url.isLocalFile() || has_cue) {
    return LoadStatus::CannotLoad;
  }

  // MIDI files have no audio of their own, the software synthesizer would have to play the whole file first, and on an external MIDI device the sound is not the synthesizer's.
  if (Song::FiletypeByExtension(QFileInfo(url.toLocalFile()).suffix()) == Song::FileType::MIDI) {
    return LoadStatus::CannotLoad;
  }

  // Are we in the middle of loading this moodbar already?
  if (requests_.contains(url)) {
    return LoadResult(LoadStatus::WillLoadAsync, requests_.value(url));
  }

  // Check if a mood file exists for this file already
  const QString filename(url.toLocalFile());

  const QStringList possible_mood_files = MoodFilenames(filename);
  for (const QString &possible_mood_file : possible_mood_files) {
    QFile file(possible_mood_file);
    if (file.exists()) {
      if (file.open(QIODevice::ReadOnly)) {
        qLog(Info) << "Loading moodbar data from" << possible_mood_file;
        const QByteArray data = file.readAll();
        file.close();
        if (!data.isEmpty()) {
          return LoadResult(LoadStatus::Loaded, data);
        }
      }
      else {
        qLog(Error) << "Failed to load moodbar data from" << possible_mood_file << file.errorString();
      }
    }
  }

  // Maybe it exists in the cache?

  QNetworkCacheMetaData disk_cache_metadata = cache_->metaData(CacheUrlEntry(filename));
  if (disk_cache_metadata.isValid()) {
    ScopedPtr<QIODevice> device_cache_file(cache_->data(disk_cache_metadata.url()));
    if (device_cache_file) {
      qLog(Info) << "Loading cached moodbar data for" << filename;
      const QByteArray data = device_cache_file->readAll();
      if (!data.isEmpty()) {
        return LoadResult(LoadStatus::Loaded, data);
      }
    }
  }

  if (!thread_->isRunning()) thread_->start(QThread::IdlePriority);

  // There was no existing file, analyze the audio file and create one.
  // The pipeline lives in the worker thread, but the last reference is usually released in the GUI thread, so delete it in its own thread, unless that thread is stopped already.
  MoodbarPipelinePtr pipeline = MoodbarPipelinePtr(new MoodbarPipeline(url), [](MoodbarPipeline *pipeline_to_delete) {
    QThread *pipeline_thread = pipeline_to_delete->thread();
    if (pipeline_thread && pipeline_thread != QThread::currentThread() && pipeline_thread->isRunning()) {
      pipeline_to_delete->deleteLater();
    }
    else {
      delete pipeline_to_delete;
    }
  });
  pipeline->moveToThread(thread_);
  SharedPtr<QMetaObject::Connection> connection = make_shared<QMetaObject::Connection>();
  *connection = QObject::connect(&*pipeline, &MoodbarPipeline::Finished, this, [this, connection, pipeline, url]() {
    RequestFinished(pipeline, url);
    QObject::disconnect(*connection);
  });

  requests_[url] = pipeline;
  queued_requests_ << url;

  MaybeTakeNextRequest();

  return LoadResult(LoadStatus::WillLoadAsync, pipeline);

}

bool MoodbarLoader::SaveToCache(QAbstractNetworkCache *cache, const QString &filename, const QByteArray &data) {

  if (data.isEmpty()) return false;

  QNetworkCacheMetaData disk_cache_metadata;
  disk_cache_metadata.setSaveToDisk(true);
  disk_cache_metadata.setUrl(CacheUrlEntry(filename));
  // Qt 6 now ignores any entry without headers, so add a fake header.
  disk_cache_metadata.setRawHeaders(QNetworkCacheMetaData::RawHeaderList() << qMakePair(QByteArray("moodbar"), QByteArray("moodbar")));

  QIODevice *device_cache_file = cache->prepare(disk_cache_metadata);
  if (!device_cache_file) return false;

  if (device_cache_file->write(data) != data.size()) {
    // The saving is kept by the cache until it's inserted or removed, and the data is incomplete.
    qLog(Error) << "Error writing moodbar data for" << filename << "to the cache" << device_cache_file->errorString();
    cache->remove(disk_cache_metadata.url());
    return false;
  }

  cache->insert(device_cache_file);

  return true;

}

bool MoodbarLoader::SaveMoodFile(const QString &mood_filename, const QByteArray &data) {

  // The mood file is written to a temporary file which replaces it when all the data is written, so a mood file which is partially written is never loaded.
  QSaveFile mood_file(mood_filename);
  if (!mood_file.open(QIODevice::WriteOnly)) {
    qLog(Error) << "Error opening mood file" << mood_filename << "for writing:" << mood_file.errorString();
    return false;
  }

  // The data is flushed before committing, before Qt 6.10 commit() ignored errors when flushing the buffered data, and replaced the mood file with the partially written data.
  // The temporary file is removed when it's not committed.
  if (mood_file.write(data) != data.size() || !mood_file.flush()) {
    qLog(Error) << "Error writing to mood file" << mood_filename << mood_file.errorString();
    return false;
  }

  if (!mood_file.commit()) {
    qLog(Error) << "Error saving mood file" << mood_filename << mood_file.errorString();
    return false;
  }

#ifdef Q_OS_WIN32
  if (!SetFileAttributes(reinterpret_cast<LPCTSTR>(mood_filename.utf16()), FILE_ATTRIBUTE_HIDDEN)) {
    qLog(Warning) << "Error setting hidden attribute for file" << mood_filename;
  }
#endif

  return true;

}

void MoodbarLoader::MaybeTakeNextRequest() {

  Q_ASSERT(QThread::currentThread() == qApp->thread());

  if (active_requests_.count() >= kMaxActiveRequests || queued_requests_.isEmpty()) {
    return;
  }

  const QUrl url = queued_requests_.takeFirst();
  active_requests_ << url;

  qLog(Info) << "Creating moodbar data for" << url.toLocalFile();

  MoodbarPipelinePtr pipeline = requests_.value(url);
  QMetaObject::invokeMethod(&*pipeline, &MoodbarPipeline::Start, Qt::QueuedConnection);

}

void MoodbarLoader::RequestFinished(MoodbarPipelinePtr pipeline, const QUrl &url) {

  Q_ASSERT(QThread::currentThread() == qApp->thread());

  if (pipeline->success()) {

    const QString filename = url.toLocalFile();

    qLog(Info) << "Moodbar data generated successfully for" << filename;

    SaveToCache(cache_, filename, pipeline->data());

    // Save the data alongside the original as well if we're configured to.
    if (save_) {
      SaveMoodFile(MoodFilenames(filename).constFirst(), pipeline->data());
    }
  }

  // Remove the request from the active list and delete it
  requests_.remove(url);
  active_requests_.remove(url);

  MaybeTakeNextRequest();

}
