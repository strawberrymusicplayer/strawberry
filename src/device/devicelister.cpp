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

#ifdef HAVE_GPOD
#  include <gpod/itdb.h>
#endif

#include <utility>

#include <QThread>
#include <QMutex>
#include <QDir>
#include <QFile>
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QUrl>

#include "devicelister.h"

#include "core/logging.h"

using namespace Qt::Literals::StringLiterals;

DeviceLister::DeviceLister(QObject *parent)
    : QObject(parent),
      thread_(nullptr),
      original_thread_(nullptr),
      next_mount_request_id_(0) {

  original_thread_ = thread();

}

DeviceLister::~DeviceLister() {

  // Last resort: the thread should already have been stopped by whoever is destroying this lister, since by the time this runs the derived part of the object no longer exists.
  StopThread();

}

// Stops the thread started by Start() and waits for it to finish. Safe to call more than once, and does nothing if the thread was never started.
// Call this before destroying the lister: once the destructor has started, the derived part of the object is gone while its thread may still be delivering events to it.
void DeviceLister::StopThread() {

  if (!thread_) return;

  thread_->quit();

  // Wait without a timeout, matching Application::~Application().
  // Giving up on a thread that has not stopped is what turns a stuck lister into a crash: this object is freed regardless, and the thread goes on delivering queued events to freed memory.
  thread_->wait();

  // The thread has finished, so it can be deleted directly. deleteLater() would not do: this typically runs while the application is being torn down, with no event loop left to deliver the deletion.
  delete thread_;
  thread_ = nullptr;

}

// Tries to start the thread and initialize the engine.  This object will be moved to the new thread.
void DeviceLister::Start() {

  // Name the object after the concrete lister, which is only known once construction has finished (metaObject() resolves to DeviceLister while the base constructor runs).
  // The thread takes the same name, which is what identifies it in a debugger or a backtrace.
  setObjectName(QLatin1String(metaObject()->className()));

  thread_ = new QThread;
  thread_->setObjectName(objectName());
  QObject::connect(thread_, &QThread::started, this, &DeviceLister::ThreadStarted);

  moveToThread(thread_);
  thread_->start();
  qLog(Debug) << this << "moved to thread" << thread_;

}

void DeviceLister::ThreadStarted() { Init(); }

// Ensure the device is mounted.  This should run asynchronously and emit DeviceMounted when it's done.
int DeviceLister::MountDeviceAsync(const QString &id) {

  const int request_id = next_mount_request_id_++;
  QMetaObject::invokeMethod(this, "MountDevice", Qt::QueuedConnection, Q_ARG(QString, id), Q_ARG(int, request_id));
  return request_id;

}

// Do whatever needs to be done to safely remove the device.
// UnmountDevice() returns true when unmounting continues after it returns, then the lister calls DeviceUnmountFinished() when it's done.
// The request is ignored when the device is already being unmounted.
void DeviceLister::UnmountDeviceAsync(const QString &id) {

  if (!DeviceUnmountStarted(id)) return;

  QMetaObject::invokeMethod(this, [this, id]() {
    if (!UnmountDevice(id)) DeviceUnmountFinished(id);
  }, Qt::QueuedConnection);

}

bool DeviceLister::IsUnmountingDevice(const QString &id) {

  QMutexLocker l(&mutex_unmounting_ids_);
  return unmounting_ids_.contains(id);

}

// Returns false when the device is already being unmounted.
bool DeviceLister::DeviceUnmountStarted(const QString &id) {

  QMutexLocker l(&mutex_unmounting_ids_);
  if (unmounting_ids_.contains(id)) return false;
  unmounting_ids_.insert(id);

  return true;

}

void DeviceLister::DeviceUnmountFinished(const QString &id) {

  QMutexLocker l(&mutex_unmounting_ids_);
  unmounting_ids_.remove(id);

}

// Called with the free space when it was read through the open connection to the device.
// Only listers which would need another connection to read it use the value.
void DeviceLister::SetDeviceFreeSpace(const QString &id, const quint64 free_space) {

  Q_UNUSED(free_space)

  UpdateDeviceFreeSpace(id);

}

void DeviceLister::MountDevice(const QString &id, const int request_id) {
  Q_EMIT DeviceMounted(id, request_id, true);
}

void DeviceLister::ExitAsync() {
  QMetaObject::invokeMethod(this, &DeviceLister::Exit, Qt::QueuedConnection);
}

void DeviceLister::Exit() {

  ShutDown();
  if (thread_) {
    moveToThread(original_thread_);
  }
  Q_EMIT ExitFinished();

}

namespace {

#ifdef HAVE_GPOD

QString GetIpodColour(Itdb_IpodModel model) {

  switch (model) {
    case ITDB_IPOD_MODEL_MINI_GREEN:
    case ITDB_IPOD_MODEL_NANO_GREEN:
    case ITDB_IPOD_MODEL_SHUFFLE_GREEN:
      return u"green"_s;

    case ITDB_IPOD_MODEL_MINI_BLUE:
    case ITDB_IPOD_MODEL_NANO_BLUE:
    case ITDB_IPOD_MODEL_SHUFFLE_BLUE:
      return u"blue"_s;

    case ITDB_IPOD_MODEL_MINI_PINK:
    case ITDB_IPOD_MODEL_NANO_PINK:
    case ITDB_IPOD_MODEL_SHUFFLE_PINK:
      return u"pink"_s;

    case ITDB_IPOD_MODEL_MINI_GOLD:
      return u"gold"_s;

    case ITDB_IPOD_MODEL_NANO_WHITE:
    case ITDB_IPOD_MODEL_VIDEO_WHITE:
      return u"white"_s;

    case ITDB_IPOD_MODEL_NANO_SILVER:
    case ITDB_IPOD_MODEL_CLASSIC_SILVER:
      return u"silver"_s;

    case ITDB_IPOD_MODEL_NANO_RED:
    case ITDB_IPOD_MODEL_SHUFFLE_RED:
      return u"red"_s;

    case ITDB_IPOD_MODEL_NANO_YELLOW:
      return u"yellow"_s;

    case ITDB_IPOD_MODEL_NANO_PURPLE:
    case ITDB_IPOD_MODEL_SHUFFLE_PURPLE:
      return u"purple"_s;

    case ITDB_IPOD_MODEL_NANO_ORANGE:
    case ITDB_IPOD_MODEL_SHUFFLE_ORANGE:
      return u"orange"_s;

    case ITDB_IPOD_MODEL_NANO_BLACK:
    case ITDB_IPOD_MODEL_VIDEO_BLACK:
    case ITDB_IPOD_MODEL_CLASSIC_BLACK:
      return u"black"_s;

    default:
      return QString();
  }

}

QString GetIpodModel(Itdb_IpodModel model) {

  switch (model) {
    case ITDB_IPOD_MODEL_MINI:
    case ITDB_IPOD_MODEL_MINI_BLUE:
    case ITDB_IPOD_MODEL_MINI_PINK:
    case ITDB_IPOD_MODEL_MINI_GREEN:
    case ITDB_IPOD_MODEL_MINI_GOLD:
      return u"mini"_s;

    case ITDB_IPOD_MODEL_NANO_WHITE:
    case ITDB_IPOD_MODEL_NANO_BLACK:
    case ITDB_IPOD_MODEL_NANO_SILVER:
    case ITDB_IPOD_MODEL_NANO_BLUE:
    case ITDB_IPOD_MODEL_NANO_GREEN:
    case ITDB_IPOD_MODEL_NANO_PINK:
    case ITDB_IPOD_MODEL_NANO_RED:
    case ITDB_IPOD_MODEL_NANO_YELLOW:
    case ITDB_IPOD_MODEL_NANO_PURPLE:
    case ITDB_IPOD_MODEL_NANO_ORANGE:
      return u"nano"_s;

    case ITDB_IPOD_MODEL_SHUFFLE:
    case ITDB_IPOD_MODEL_SHUFFLE_SILVER:
    case ITDB_IPOD_MODEL_SHUFFLE_PINK:
    case ITDB_IPOD_MODEL_SHUFFLE_BLUE:
    case ITDB_IPOD_MODEL_SHUFFLE_GREEN:
    case ITDB_IPOD_MODEL_SHUFFLE_ORANGE:
    case ITDB_IPOD_MODEL_SHUFFLE_RED:
      return u"shuffle"_s;

    case ITDB_IPOD_MODEL_COLOR:
    case ITDB_IPOD_MODEL_REGULAR:
    case ITDB_IPOD_MODEL_CLASSIC_SILVER:
    case ITDB_IPOD_MODEL_CLASSIC_BLACK:
    case ITDB_IPOD_MODEL_VIDEO_WHITE:
    case ITDB_IPOD_MODEL_VIDEO_BLACK:
      return u"standard"_s;

    case ITDB_IPOD_MODEL_COLOR_U2:
    case ITDB_IPOD_MODEL_REGULAR_U2:
      return u"U2"_s;

    default:
      return QString();
  }

}

#endif
}  // namespace

QUrl DeviceLister::MakeUrlFromLocalPath(const QString &path, const bool is_ipod) {

  if (is_ipod) {
    QUrl ret;
    ret.setScheme(u"ipod"_s);
    ret.setPath(QDir::fromNativeSeparators(path));
    return ret;
  }

  return QUrl::fromLocalFile(path);

}

// This and GuessIconForPath() read files on the device, which can block when the device is slow, so they should be called in the thread of the lister and not in the GUI thread.
bool DeviceLister::IsIpod(const QString &path) {
  return QFile::exists(path + "/iTunes_Control"_L1) ||
    QFile::exists(path + "/iPod_Control"_L1) ||
    QFile::exists(path + "/iTunes/iTunes_Control"_L1);
}

// The first icon which can be loaded is used, so the icon for the model and colour is first, and the general iPod icon is last.
// Only the models and colours we have an icon for are added.
QVariantList DeviceLister::GuessIconForPath(const QString &path) {

  QVariantList ret;

#ifdef HAVE_GPOD
  if (IsIpod(path)) {
    Itdb_Device *device = itdb_device_new();
    itdb_device_set_mountpoint(device, path.toLocal8Bit().constData());
    const Itdb_IpodInfo *info = itdb_device_get_ipod_info(device);

    if (info) {
      const QString model = GetIpodModel(info->ipod_model);
      const QString colour = GetIpodColour(info->ipod_model);
      QStringList icon_names;
      if (!model.isEmpty()) {
        if (!colour.isEmpty()) {
          icon_names << QStringLiteral("multimedia-player-ipod-%1-%2").arg(model, colour);
        }
        icon_names << QStringLiteral("multimedia-player-ipod-%1").arg(model);
        icon_names << QStringLiteral("device-ipod-%1").arg(model);
      }
      for (const QString &icon_name : std::as_const(icon_names)) {
        if (QFile::exists(QStringLiteral(":/icons/64x64/%1.png").arg(icon_name))) ret << icon_name;
      }
    }
    ret << u"device-ipod"_s;

    itdb_device_free(device);

  }
#else
  Q_UNUSED(path)
#endif

  return ret;

}

QVariantList DeviceLister::GuessIconForModel(const QString &vendor, const QString &model) {

  QVariantList ret;
  if (vendor.startsWith("Google"_L1) && model.contains("Nexus"_L1)) {
    ret << u"phone-google-nexus-one"_s;
  }
  return ret;

}
