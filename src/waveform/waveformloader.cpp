/*
 * Strawberry Music Player
 * Copyright 2026, Strawberry contributors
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

#include "waveformloader.h"

#include <algorithm>
#include <memory>

#include <QtGlobal>
#include <QObject>
#include <QThread>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QSaveFile>
#include <QStringList>
#include <QNetworkDiskCache>
#include <QByteArray>
#include <QString>
#include <QUrl>

#include "includes/scoped_ptr.h"
#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/song.h"
#include "core/settings.h"
#include "core/standardpaths.h"
#include "constants/waveformsettings.h"

#include "waveformbuilder.h"
#include "waveformpipeline.h"

#ifdef Q_OS_WIN32
#  include <windows.h>
#endif

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

namespace {
// Maximum on-disk size of the waveform QNetworkDiskCache.
constexpr qint64 kMaxCacheSizeBytes = 60LL * 1024LL * 1024LL;
}  // namespace

WaveformLoader::WaveformLoader(QObject *parent)
    : QObject(parent),
      cache_(new QNetworkDiskCache(this)),
      thread_(new QThread(this)),
      kMaxActiveRequests(std::max(1, QThread::idealThreadCount() / 2)),
      save_(false) {

  setObjectName(QLatin1String(QObject::metaObject()->className()));
  thread_->setObjectName(objectName());

  cache_->setCacheDirectory(StandardPaths::WritableLocation(StandardPaths::StandardLocation::CacheLocation) + u"/waveform"_s);
  cache_->setMaximumCacheSize(kMaxCacheSizeBytes);

  ReloadSettings();

}

WaveformLoader::~WaveformLoader() {

  // Stop queuing new work, then tear down any in-flight pipeline on the worker thread (where its GStreamer objects live) before stopping that thread.
  // quit() alone only ends the event loop and does not interrupt a running decode, and releasing the pipeline QSharedPointers here (on the GUI thread) would run the GStreamer teardown on the wrong thread.
  // A BlockingQueued call to Shutdown() drains each decode on its own thread; the worker event loop is free between Start() returning and Finish() being posted, so this does not deadlock.
  queued_requests_.clear();
  if (thread_->isRunning()) {
    const QList<WaveformPipelinePtr> pipelines = requests_.values();
    for (int i = 0; i < pipelines.count(); i++) {
      WaveformPipelinePtr pipeline = pipelines.value(i);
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

void WaveformLoader::ReloadSettings() {

  Settings s;
  s.beginGroup(WaveformSettings::kSettingsGroup);
  save_ = s.value(WaveformSettings::kSave, WaveformSettings::kDefaultSave).toBool();
  s.endGroup();

  Q_EMIT SettingsReloaded();

}

QStringList WaveformLoader::WaveformFilenames(const QString &song_filename) {

  const QFileInfo file_info(song_filename);
  const QString dir_path(file_info.dir().path());
  // Key on the full file name including extension so different encodings of the same track in one folder (e.g. track.mp3 and track.flac) get distinct sidecars instead of colliding on a shared base name.
  const QString waveform_filename = file_info.fileName() + u".waveform"_s;

  return QStringList() << dir_path + u"/."_s + waveform_filename
                       << dir_path + QLatin1Char('/') + waveform_filename;

}

QUrl WaveformLoader::CacheUrlEntry(const QString &filename) {

  return QUrl(QString::fromLatin1(QUrl::toPercentEncoding(filename)));

}

WaveformLoader::LoadResult WaveformLoader::Load(const QUrl &url, const bool has_cue) {

  if (!url.isLocalFile() || has_cue) {
    return LoadStatus::CannotLoad;
  }

  // MIDI files have no audio of their own, the software synthesizer would have to play the whole file first, and on an external MIDI device the sound is not the synthesizer's.
  if (Song::FiletypeByExtension(QFileInfo(url.toLocalFile()).suffix()) == Song::FileType::MIDI) {
    return LoadStatus::CannotLoad;
  }

  // Are we in the middle of loading this waveform already?
  if (requests_.contains(url)) {
    return LoadResult(LoadStatus::WillLoadAsync, requests_.value(url));
  }

  const QString filename(url.toLocalFile());

  // Check if a waveform sidecar file exists for this file already.
  const QStringList possible_waveform_files = WaveformFilenames(filename);
  for (const QString &possible_waveform_file : possible_waveform_files) {
    QFile file(possible_waveform_file);
    if (file.exists()) {
      if (file.open(QIODevice::ReadOnly)) {
        // The format is fixed-size.
        // Reject anything that isn't exactly the expected length before reading, so a corrupt or hostile sidecar in the user's music folder can't force an unbounded allocation.
        if (file.size() != WaveformBuilder::kWaveformBlobBytes) {
          qLog(Warning) << "Discarding waveform sidecar with unexpected size for" << possible_waveform_file;
          file.close();
          continue;
        }
        qLog(Info) << "Loading waveform data from" << possible_waveform_file;
        const QByteArray data = file.readAll();
        file.close();
        if (WaveformBuilder::IsValidBlob(data)) {
          return LoadResult(LoadStatus::Loaded, data);
        }
        qLog(Warning) << "Discarding invalid sidecar waveform data for" << possible_waveform_file;
      }
      else {
        qLog(Error) << "Failed to load waveform data from" << possible_waveform_file << file.errorString();
      }
    }
  }

  // Maybe it exists in the cache?

  QNetworkCacheMetaData disk_cache_metadata = cache_->metaData(CacheUrlEntry(filename));
  if (disk_cache_metadata.isValid()) {
    ScopedPtr<QIODevice> device_cache_file(cache_->data(disk_cache_metadata.url()));
    if (device_cache_file) {
      qLog(Debug) << "Loading cached waveform data for" << filename;
      // Bound the read: a valid entry is exactly kWaveformBlobBytes.
      // Reading one extra byte lets IsValidBlob reject an over-long (corrupt) entry on the size check rather than deserializing it.
      const QByteArray data = device_cache_file->read(WaveformBuilder::kWaveformBlobBytes + 1);
      // Validate the blob (magic, version, declared length) before handing it to the consumer.
      // A truncated, corrupt or future-version entry is treated as a cache miss and regenerated rather than deserialized into garbage.
      if (WaveformBuilder::IsValidBlob(data)) {
        return LoadResult(LoadStatus::Loaded, data);
      }
      qLog(Warning) << "Discarding invalid cached waveform data for" << filename;
    }
  }

  if (!thread_->isRunning()) thread_->start(QThread::IdlePriority);

  // There was no existing data, analyze the audio file and create one.
  // The pipeline lives in the worker thread, but the last reference is usually released in the GUI thread, so delete it in its own thread, unless that thread is stopped already.
  WaveformPipelinePtr pipeline = WaveformPipelinePtr(new WaveformPipeline(url), [](WaveformPipeline *pipeline_to_delete) {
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
  *connection = QObject::connect(&*pipeline, &WaveformPipeline::Finished, this, [this, connection, pipeline, url]() {
    RequestFinished(pipeline, url);
    QObject::disconnect(*connection);
  });

  requests_[url] = pipeline;
  queued_requests_ << url;

  MaybeTakeNextRequest();

  return LoadResult(LoadStatus::WillLoadAsync, pipeline);

}

void WaveformLoader::MaybeTakeNextRequest() {

  Q_ASSERT(QThread::currentThread() == qApp->thread());

  if (active_requests_.count() >= kMaxActiveRequests || queued_requests_.isEmpty()) {
    return;
  }

  const QUrl url = queued_requests_.takeFirst();
  active_requests_ << url;

  qLog(Debug) << "Creating waveform data for" << url.toLocalFile();

  WaveformPipelinePtr pipeline = requests_.value(url);
  QMetaObject::invokeMethod(&*pipeline, &WaveformPipeline::Start, Qt::QueuedConnection);

}

void WaveformLoader::RequestFinished(WaveformPipelinePtr pipeline, const QUrl &url) {

  Q_ASSERT(QThread::currentThread() == qApp->thread());

  if (pipeline->success()) {

    const QString filename = url.toLocalFile();

    qLog(Debug) << "Waveform data generated successfully for" << filename;

    // Save the data in the cache
    QNetworkCacheMetaData disk_cache_metadata;
    disk_cache_metadata.setSaveToDisk(true);
    disk_cache_metadata.setUrl(CacheUrlEntry(filename));
    // Qt 6 now ignores any entry without headers, so add a fake header.
    disk_cache_metadata.setRawHeaders(QNetworkCacheMetaData::RawHeaderList() << qMakePair(QByteArray("waveform"), QByteArray("waveform")));

    QIODevice *device_cache_file = cache_->prepare(disk_cache_metadata);
    if (device_cache_file) {
      const qint64 expected = pipeline->data().size();
      const qint64 data_written = device_cache_file->write(pipeline->data());
      if (data_written == expected) {
        cache_->insert(device_cache_file);
      }
      else {
        qLog(Warning) << "Short write to waveform cache for" << filename;
      }
    }

    // Save the data alongside the original as well if we're configured to.
    // QSaveFile writes to a temporary file in the same directory and commits it atomically on success, so a crash or short write cannot leave a corrupt sidecar next to the user's music file.
    if (save_) {
      QStringList waveform_filenames = WaveformFilenames(url.toLocalFile());
      const QString waveform_filename(waveform_filenames[0]);  // hidden variant first
      QSaveFile waveform_file(waveform_filename);
      if (waveform_file.open(QIODevice::WriteOnly)) {
        const qint64 data_written = waveform_file.write(pipeline->data());
        if (data_written == pipeline->data().size() && waveform_file.commit()) {
#ifdef Q_OS_WIN32
          if (!SetFileAttributes(reinterpret_cast<LPCTSTR>(waveform_filename.utf16()), FILE_ATTRIBUTE_HIDDEN)) {
            qLog(Warning) << "Error setting hidden attribute for file" << waveform_filename;
          }
#endif
        }
        else {
          qLog(Error) << "Error writing waveform sidecar" << waveform_filename << waveform_file.errorString();
          // QSaveFile::commit() failure or cancelWriting() leaves no partial file.
        }
      }
      else {
        qLog(Error) << "Error opening waveform file" << waveform_filename << "for writing:" << waveform_file.errorString();
      }
    }
  }

  // Remove the request from the active list and delete it
  requests_.remove(url);
  active_requests_.remove(url);

  MaybeTakeNextRequest();

}
