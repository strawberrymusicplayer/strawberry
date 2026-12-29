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

#ifndef CREDENTIALSBACKENDINTERFACE_H
#define CREDENTIALSBACKENDINTERFACE_H

#include <functional>

#include <QObject>
#include <QString>

#include "credentialsresult.h"

class CredentialsBackendInterface : public QObject {
  Q_OBJECT

 public:
  explicit CredentialsBackendInterface(QObject *parent = nullptr) : QObject(parent) {}

  using AvailableCallback = std::function<void(const bool available)>;
  using ResultCallback = std::function<void(const CredentialsResult &credentials_result)>;

  virtual QString name() const = 0;

  virtual bool secure() const { return true; }

  virtual void CheckAvailable(const AvailableCallback &available_callback) = 0;

  virtual void ReadPassword(const QString &service, const ResultCallback &callback) = 0;

  virtual void SavePassword(const QString &service, const QString &password, const ResultCallback &callback) = 0;

  virtual void DeletePassword(const QString &service, const ResultCallback &callback) = 0;
};

#endif  // CREDENTIALSBACKENDINTERFACE_H
