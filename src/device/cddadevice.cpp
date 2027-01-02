/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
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

#include <cstddef>

#include <cdio/types.h>
#include <cdio/cdio.h>
#include <cdio/mmc.h>
#include <cdio/mmc_ll_cmds.h>

#include <chrono>
#include <utility>

#include <QString>
#include <QUrl>
#include <QTimer>
#include <QFutureWatcher>
#include <QtConcurrentRun>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "utilities/urlutils.h"
#include "collection/collectionmodel.h"
#include "cddasongloader.h"
#include "connecteddevice.h"
#include "cddadevice.h"

class DeviceLister;
class DeviceManager;

using namespace std::chrono_literals;

CDDADevice::CDDADevice(const QUrl &url,
                       DeviceLister *lister,
                       const QString &unique_id,
                       DeviceManager *device_manager,
                       const SharedPtr<TaskManager> task_manager,
                       const SharedPtr<Database> database,
                       const SharedPtr<TaggerClient> tagger_client,
                       const SharedPtr<AlbumCoverLoader> albumcover_loader,
                       const int database_id,
                       const bool first_time,
                       QObject *parent)
    : ConnectedDevice(url, lister, unique_id, device_manager, task_manager, database, tagger_client, albumcover_loader, database_id, first_time, parent),
      cdda_song_loader_(url),
      cdio_(nullptr),
      media_state_(MediaState::Unknown),
      timer_disc_changed_(new QTimer(this)),
      drive_state_watcher_(new QFutureWatcher<DriveState>(this)),
      reading_drive_state_(false),
      connecting_(false),
      closing_(false),
      ignore_media_changed_(false) {

  timer_disc_changed_->setInterval(1s);

  QObject::connect(&cdda_song_loader_, &CDDASongLoader::SongsLoaded, this, &CDDADevice::SongsLoaded);
  QObject::connect(&cdda_song_loader_, &CDDASongLoader::SongsUpdated, this, &CDDADevice::SongsLoaded);
  QObject::connect(&cdda_song_loader_, &CDDASongLoader::LoadError, this, &CDDADevice::SongLoadingError);
  QObject::connect(&cdda_song_loader_, &CDDASongLoader::LoadingFinished, this, &CDDADevice::SongLoadingFinished);
  QObject::connect(this, &CDDADevice::SongsDiscovered, collection_model_, &CollectionModel::AddReAddOrUpdate);
  QObject::connect(timer_disc_changed_, &QTimer::timeout, this, &CDDADevice::CheckDiscChanged);
  QObject::connect(drive_state_watcher_, &QFutureWatcher<DriveState>::finished, this, &CDDADevice::DriveStateRead);

}

CDDADevice::~CDDADevice() {

  drive_state_watcher_->waitForFinished();

  if (cdio_) {
    cdio_destroy(cdio_);
    cdio_ = nullptr;
  }

}

// The drive is opened in ConnectAsync().
bool CDDADevice::Init() { return true; }

void CDDADevice::ConnectAsync() {

  connecting_ = true;
  ReadDriveStateAsync();

}

// The drive can't be ejected while it's open, so when it's still read, the device is closed when that is finished.
void CDDADevice::Close() {

  closing_ = true;
  WatchForDiscChanges(false);

  if (!reading_drive_state_) {
    ConnectedDevice::Close();
  }

}

void CDDADevice::WatchForDiscChanges(const bool watch) {

  if (watch && !timer_disc_changed_->isActive()) {
    timer_disc_changed_->start();
  }
  else if (!watch && timer_disc_changed_->isActive()) {
    timer_disc_changed_->stop();
  }

}

CDDADevice::MediaState CDDADevice::GetMediaState() const {

  if (!cdio_) return MediaState::Unknown;

  // Query the current media status instead of relying only on media change events.
  // On Windows the operating system polls the drive itself and consumes the media events, so cdio_get_media_changed() never reports a disc change there.
  uint8_t event_status[2] = { 0, 0 };
  if (mmc_get_event_status(cdio_, event_status) != DRIVER_OP_SUCCESS) {
    return MediaState::Unknown;
  }

  const bool media_present = (event_status[1] & 0x02) != 0;
  if (!media_present) return MediaState::NoMedia;

  // The disc can be present but not ready yet while the drive is spinning up.
  if (mmc_test_unit_ready(cdio_, 0) != DRIVER_OP_SUCCESS) {
    return MediaState::NoMedia;
  }

  return MediaState::MediaReady;

}

// The drive can take seconds to answer, for example while it's spinning up, so it's only used in the thread pool, by one thread at a time.
CDDADevice::DriveState CDDADevice::ReadDriveState() {

  if (!cdio_) {
    cdio_ = cdio_open(Utilities::CDDADeviceFromUrlPath(url_.path()).toLocal8Bit().constData(), DRIVER_DEVICE);
  }

  DriveState drive_state;
  if (!cdio_) return drive_state;

  drive_state.opened = true;
  drive_state.media_changed = cdio_get_media_changed(cdio_) == 1;
  drive_state.media_state = GetMediaState();

  return drive_state;

}

void CDDADevice::ReadDriveStateAsync() {

  if (reading_drive_state_) return;

  reading_drive_state_ = true;
  drive_state_watcher_->setFuture(QtConcurrent::run(&CDDADevice::ReadDriveState, this));

}

void CDDADevice::CheckDiscChanged() {

  if (closing_ || cdda_song_loader_.IsActive()) return;

  ReadDriveStateAsync();

}

void CDDADevice::DriveOpened(const DriveState &drive_state) {

  if (!drive_state.opened) {
    qLog(Error) << "Could not open CD drive" << url_;
    Q_EMIT DeviceConnectFinished(unique_id_, false);
    return;
  }

  media_state_ = drive_state.media_state;

  LoadSongs();

  WatchForDiscChanges(true);

  Q_EMIT DeviceConnectFinished(unique_id_, true);

}

void CDDADevice::DriveStateRead() {

  reading_drive_state_ = false;
  const DriveState drive_state = drive_state_watcher_->result();

  if (closing_) {
    ConnectedDevice::Close();
    return;
  }

  if (connecting_) {
    connecting_ = false;
    DriveOpened(drive_state);
    return;
  }

  // An empty drive is not an error, the songs are loaded when a disc is inserted.
  const QString loading_error = std::exchange(loading_error_, QString());
  if (!loading_error.isEmpty() && drive_state.media_state != MediaState::NoMedia) {
    Q_EMIT Error(tr("Could not read the CD: %1").arg(loading_error));
  }

  if (!drive_state.opened || cdda_song_loader_.IsActive()) return;

  bool disc_changed = drive_state.media_changed && !ignore_media_changed_;
  ignore_media_changed_ = false;

  if (drive_state.media_state != MediaState::Unknown) {
    // Also treat the first known state as a change, in case the media state could not be determined when the device was connected.
    if (drive_state.media_state != media_state_) {
      disc_changed = true;
    }
    media_state_ = drive_state.media_state;
  }

  if (!disc_changed) return;

  cdda_song_loader_.CancelLoadingTags();

  if (drive_state.media_state == MediaState::NoMedia) {
    qLog(Debug) << "CD removed, clearing songs";
    SongsLoaded();
    return;
  }

  qLog(Debug) << "CD changed, reloading songs";
  SongsLoaded();
  LoadSongs();

}

void CDDADevice::LoadSongs() {

  cdda_song_loader_.LoadSongs();
  WatchForDiscChanges(false);

}

// The drive reports a disc which was just loaded as changed, that is ignored, otherwise it would be loaded again.
void CDDADevice::SongsLoaded(const SongList &songs) {

  collection_model_->Reset();
  Q_EMIT SongsDiscovered(songs);
  song_count_ = songs.size();
  ignore_media_changed_ = true;

}

// The error is only shown when the disc could not be read, not when the tags could not be loaded from MusicBrainz, since the songs can be played without them.
// It's shown in DriveStateRead(), when it's known that there is a disc in the drive.
void CDDADevice::SongLoadingError(const QString &error) {

  ignore_media_changed_ = true;

  if (song_count_ > 0 || closing_) return;

  loading_error_ = error;
  ReadDriveStateAsync();

}

void CDDADevice::SongLoadingFinished() {

  if (!closing_) WatchForDiscChanges(true);

}
