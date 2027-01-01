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

#ifndef CDDALISTER_H
#define CDDALISTER_H

#include <config.h>

#include <QtGlobal>
#include <QObject>
#include <QMetaType>
#include <QMutex>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QUrl>

#include "devicelister.h"

class CDDALister : public DeviceLister {
  Q_OBJECT

 public:
  explicit CDDALister(QObject *parent = nullptr) : DeviceLister(parent) {}

  QStringList DeviceUniqueIDs() override;
  QVariantList DeviceIcons(const QString &id) override;
  QString DeviceManufacturer(const QString &id) override;
  QString DeviceModel(const QString &id) override;
  quint64 DeviceCapacity(const QString &id) override;
  quint64 DeviceFreeSpace(const QString &id) override;
  QVariantMap DeviceHardwareInfo(const QString &id) override;
  bool AskForScan(const QString &id) const override;
  QString MakeFriendlyName(const QString &id) override;
  QList<QUrl> MakeDeviceUrls(const QString &id) override;
  bool UnmountDevice(const QString &id) override;
  void UpdateDeviceFreeSpace(const QString &id) override;
  bool Init() override;
  bool CopyMusic() override { return false; }

 private:
  struct DriveInfo {
    QString manufacturer;
    QString model;
  };

  static DriveInfo ReadDriveInfo(const QString &device);

 private:
  QMutex mutex_;
  QMap<QString, DriveInfo> drives_;
};

#endif  // CDDALISTER_H
