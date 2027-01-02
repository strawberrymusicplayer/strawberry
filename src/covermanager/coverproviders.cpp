/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2018-2027, Jonas Kvinge <jonas@jkvinge.net>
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
#include <utility>

#include <QObject>
#include <QMutex>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>

#include "core/logging.h"
#include "settings/settings.h"
#include "coverprovider.h"
#include "coverproviders.h"

#include "constants/coverssettings.h"

int CoverProviders::NextOrderId = 0;

CoverProviders::CoverProviders(QObject *parent) : QObject(parent) {}

CoverProviders::~CoverProviders() {

  while (!cover_providers_.isEmpty()) {
    delete cover_providers_.firstKey();
  }

}

// The saved order has all providers, and the enabled providers are saved separately.
// Settings saved by previous versions only have the enabled providers, and new providers are not in the saved order, so the remaining providers are added last.
void CoverProviders::ReloadSettings() {

  QList<CoverProvider*> old_providers = List();
  std::stable_sort(old_providers.begin(), old_providers.end(), ProviderCompareOrder);

  QStringList default_providers_enabled;
  for (CoverProvider *provider : std::as_const(old_providers)) {
    provider->ReloadSettings();
    if (provider->enabled()) default_providers_enabled << provider->name();  // clazy:exclude=reserve-candidates
  }

  Settings s;
  s.beginGroup(CoversSettings::kSettingsGroup);
  const QStringList providers_enabled = s.value(CoversSettings::kProviders, default_providers_enabled).toStringList();
  const QStringList providers_order = s.value(CoversSettings::kProvidersOrder).toStringList();
  s.endGroup();

  QList<CoverProvider*> new_providers;
  new_providers.reserve(old_providers.count());
  const QStringList names = providers_order + providers_enabled;
  for (const QString &name : names) {
    CoverProvider *provider = ProviderByName(name);
    if (provider && !new_providers.contains(provider)) new_providers << provider;
  }
  for (CoverProvider *provider : std::as_const(old_providers)) {
    if (!new_providers.contains(provider)) new_providers << provider;
  }

  int i = 0;
  for (CoverProvider *provider : std::as_const(new_providers)) {
    provider->set_enabled(providers_enabled.contains(provider->name()));
    provider->set_order(++i);
  }

}

bool CoverProviders::ProviderCompareOrder(CoverProvider *a, CoverProvider *b) {
  return a->order() < b->order();
}

bool CoverProviders::HasAnyProviders() const {

  QMutexLocker locker(&mutex_);

  return !cover_providers_.isEmpty();

}

QList<CoverProvider*> CoverProviders::List() const {

  QMutexLocker locker(&mutex_);

  return cover_providers_.keys();

}

CoverProvider *CoverProviders::ProviderByName(const QString &name) const {

  QMutexLocker locker(&mutex_);
  const QList<CoverProvider*> cover_providers = cover_providers_.keys();
  for (CoverProvider *provider : cover_providers) {
    if (provider->name() == name) return provider;
  }
  return nullptr;

}

void CoverProviders::AddProvider(CoverProvider *provider) {

  {
    QMutexLocker locker(&mutex_);
    cover_providers_.insert(provider, provider->name());
    QObject::connect(provider, &CoverProvider::destroyed, this, [this, provider]() { RemoveProvider(provider); });
    // Increment under the mutex - NextOrderId is a plain static int shared by all registrations.
    provider->set_order(++NextOrderId);
  }

  qLog(Debug) << "Registered cover provider" << provider->name();

}

void CoverProviders::RemoveProvider(CoverProvider *provider) {

  if (!provider) return;

  // It's not safe to dereference provider at this point because it might have already been destroyed.

  QString name;

  {
    QMutexLocker locker(&mutex_);
    name = cover_providers_.take(provider);
  }

  if (name.isNull()) {
    qLog(Debug) << "Tried to remove a cover provider that was not registered";
  }
  else {
    qLog(Debug) << "Unregistered cover provider" << name;
  }

}

int CoverProviders::NextId() { return next_id_.fetchAndAddRelaxed(1); }
