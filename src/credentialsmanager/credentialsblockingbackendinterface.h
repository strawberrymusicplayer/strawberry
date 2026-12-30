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

#ifndef CREDENTIALSBLOCKINGBACKENDINTERFACE_H
#define CREDENTIALSBLOCKINGBACKENDINTERFACE_H

#include <QString>

#include "credentialsresult.h"

class CredentialsBlockingBackendInterface {
 public:
  explicit CredentialsBlockingBackendInterface() = default;
  virtual ~CredentialsBlockingBackendInterface() = default;

  virtual QString name() const = 0;

  virtual bool secure() const { return true; }

  virtual bool IsAvailable() = 0;

  virtual CredentialsResult ReadPassword(const QString &service) = 0;

  virtual CredentialsResult SavePassword(const QString &service, const QString &password) = 0;

  virtual CredentialsResult DeletePassword(const QString &service) = 0;

 private:
  Q_DISABLE_COPY(CredentialsBlockingBackendInterface)
};

#endif  // CREDENTIALSBLOCKINGBACKENDINTERFACE_H
