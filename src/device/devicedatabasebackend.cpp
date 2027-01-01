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

#include <utility>

#include <QObject>
#include <QThread>
#include <QMutex>
#include <QIODevice>
#include <QFile>
#include <QByteArray>
#include <QString>
#include <QSqlDatabase>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/database.h"
#include "core/sqlquery.h"
#include "core/scopedsqltransaction.h"
#include "devicedatabasebackend.h"

using namespace Qt::Literals::StringLiterals;

namespace {
constexpr int kDeviceSchemaVersion = 7;
}

DeviceDatabaseBackend::DeviceDatabaseBackend(QObject *parent)
    : QObject(parent),
      db_(nullptr),
      original_thread_(nullptr) {

  setObjectName(QLatin1String(QObject::metaObject()->className()));

  original_thread_ = thread();

}

void DeviceDatabaseBackend::Init(SharedPtr<Database> db) { db_ = db; }

void DeviceDatabaseBackend::Close() {

  if (db_) {
    QMutexLocker l(db_->Mutex());
    db_->Close();
  }

}

void DeviceDatabaseBackend::ExitAsync() {
  QMetaObject::invokeMethod(this, &DeviceDatabaseBackend::Exit, Qt::QueuedConnection);
}

void DeviceDatabaseBackend::Exit() {

  Q_ASSERT(QThread::currentThread() == thread());
  Close();
  moveToThread(original_thread_);
  Q_EMIT ExitFinished();

}

DeviceDatabaseBackend::DeviceList DeviceDatabaseBackend::GetAllDevices() {

  DeviceList ret;
  DeviceList old_devices;

  {
    QMutexLocker l(db_->Mutex());
    QSqlDatabase db(db_->Connect());
    SqlQuery q(db);
    q.prepare(u"SELECT ROWID, unique_id, friendly_name, size, icon, schema_version, transcode_mode, transcode_format, albumcover_copy, albumcover_type, albumcover_max_size FROM devices"_s);
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return ret;
    }

    while (q.next()) {
      Device dev;
      dev.id_ = q.value(0).toInt();
      dev.unique_id_ = q.value(1).toString();
      dev.friendly_name_ = q.value(2).toString();
      dev.size_ = q.value(3).toULongLong();
      dev.icon_name_ = q.value(4).toString();
      int schema_version = q.value(5).toInt();
      dev.transcode_mode_ = static_cast<MusicStorage::TranscodeMode>(q.value(6).toInt());
      dev.transcode_format_ = static_cast<Song::FileType>(q.value(7).toInt());
      dev.albumcover_options_.copy = q.value(8).toBool();
      dev.albumcover_options_.type = static_cast<MusicStorage::AlbumCoverType>(q.value(9).toInt());
      dev.albumcover_options_.max_size = q.value(10).toInt();
      if (schema_version < kDeviceSchemaVersion) {  // Device is using old schema, drop it.
        old_devices << dev;
      }
      else {
        ret << dev;
      }
    }
  }

  for (const Device &dev : std::as_const(old_devices)) {
    RemoveDevice(dev.id_);
  }

  Close();

  return ret;

}

int DeviceDatabaseBackend::AddDevice(const Device &device) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  // Without a transaction, the device row and its tables would be saved even when a later statement fails.
  ScopedSqlTransaction t(&db);
  if (!t.started()) {
    db_->ReportError(tr("Could not add the device %1 to the database, the transaction could not be started: %2").arg(device.friendly_name_, t.error()));
    return -1;
  }

  // Insert the device into the devices table
  SqlQuery q(db);
  q.prepare(u"INSERT INTO devices (unique_id, friendly_name, size, icon, transcode_mode, transcode_format, albumcover_copy, albumcover_type, albumcover_max_size) VALUES (:unique_id, :friendly_name, :size, :icon, :transcode_mode, :transcode_format, :albumcover_copy, :albumcover_type, :albumcover_max_size)"_s);
  q.BindValue(u":unique_id"_s, device.unique_id_);
  q.BindValue(u":friendly_name"_s, device.friendly_name_);
  q.BindValue(u":size"_s, device.size_);
  q.BindValue(u":icon"_s, device.icon_name_);
  q.BindValue(u":transcode_mode"_s, static_cast<int>(device.transcode_mode_));
  q.BindValue(u":transcode_format"_s, static_cast<int>(device.transcode_format_));
  q.BindValue(u":albumcover_copy"_s, device.albumcover_options_.copy);
  q.BindValue(u":albumcover_type"_s, static_cast<int>(device.albumcover_options_.type));
  q.BindValue(u":albumcover_max_size"_s, device.albumcover_options_.max_size);
  if (!q.Exec()) {
    db_->ReportErrors(q);
    return -1;
  }
  int id = q.lastInsertId().toInt();

  // Create the songs tables for the device
  QString filename(":/schema/device-schema.sql"_L1);
  QFile schema_file(filename);
  if (!schema_file.open(QIODevice::ReadOnly)) {
    qFatal("Couldn't open schema file %s: %s", filename.toUtf8().constData(), schema_file.errorString().toUtf8().constData());
  }
  QString schema = QString::fromUtf8(schema_file.readAll());
  schema.replace("%deviceid"_L1, QString::number(id));

  // The device row is rolled back with the transaction when its tables can't be created.
  QString error;
  if (!db_->ExecSchemaCommands(db, schema, 0, error, true)) {
    qLog(Error) << "Could not create the tables for device" << device.unique_id_ << error;
    return -1;
  }

  // The commit is rolled back when it fails, so the device isn't in the database.
  if (!t.Commit()) {
    db_->ReportError(tr("Could not add the device %1 to the database, the changes could not be saved: %2").arg(device.friendly_name_, t.error()));
    return -1;
  }

  return id;

}

void DeviceDatabaseBackend::RemoveDevice(const int id) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  ScopedSqlTransaction t(&db);
  if (!t.started()) {
    db_->ReportError(tr("Could not remove the device from the database, the transaction could not be started: %1").arg(t.error()));
    return;
  }

  // Remove the device from the devices table
  {
    SqlQuery q(db);
    q.prepare(u"DELETE FROM devices WHERE ROWID=:id"_s);
    q.BindValue(u":id"_s, id);
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
  }

  // Remove the songs tables for the device
  {
    SqlQuery q(db);
    q.prepare(QStringLiteral("DROP TABLE device_%1_songs").arg(id));
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
  }

  {
    SqlQuery q(db);
    q.prepare(QStringLiteral("DROP TABLE IF EXISTS device_%1_fts").arg(id));
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
  }

  {
    SqlQuery q(db);
    q.prepare(QStringLiteral("DROP TABLE device_%1_directories").arg(id));
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
  }

  {
    SqlQuery q(db);
    q.prepare(QStringLiteral("DROP TABLE device_%1_subdirectories").arg(id));
    if (!q.Exec()) {
      db_->ReportErrors(q);
      return;
    }
  }

  if (!t.Commit()) {
    db_->ReportError(tr("Could not remove the device from the database, the changes could not be saved: %1").arg(t.error()));
  }

}

void DeviceDatabaseBackend::SetUniqueId(const int id, const QString &unique_id) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  SqlQuery q(db);
  q.prepare(u"UPDATE devices SET unique_id=:unique_id WHERE ROWID=:id"_s);
  q.BindValue(u":unique_id"_s, unique_id);
  q.BindValue(u":id"_s, id);
  if (!q.Exec()) {
    db_->ReportErrors(q);
  }

}

void DeviceDatabaseBackend::SetDeviceOptions(const int id, const QString &friendly_name, const QString &icon_name, const MusicStorage::TranscodeMode mode, const Song::FileType format, const MusicStorage::AlbumCoverOptions &albumcover_options) {

  QMutexLocker l(db_->Mutex());
  QSqlDatabase db(db_->Connect());

  SqlQuery q(db);
  q.prepare(QStringLiteral("UPDATE devices"
                           " SET friendly_name=:friendly_name,"
                           "     icon=:icon_name,"
                           "     transcode_mode=:transcode_mode,"
                           "     transcode_format=:transcode_format,"
                           "     albumcover_copy=:albumcover_copy,"
                           "     albumcover_type=:albumcover_type,"
                           "     albumcover_max_size=:albumcover_max_size"
                           " WHERE ROWID=:id"));
  q.BindValue(u":friendly_name"_s, friendly_name);
  q.BindValue(u":icon_name"_s, icon_name);
  q.BindValue(u":transcode_mode"_s, static_cast<int>(mode));
  q.BindValue(u":transcode_format"_s, static_cast<int>(format));
  q.BindValue(u":albumcover_copy"_s, albumcover_options.copy);
  q.BindValue(u":albumcover_type"_s, static_cast<int>(albumcover_options.type));
  q.BindValue(u":albumcover_max_size"_s, albumcover_options.max_size);
  q.BindValue(u":id"_s, id);
  if (!q.Exec()) {
    db_->ReportErrors(q);
  }

}
