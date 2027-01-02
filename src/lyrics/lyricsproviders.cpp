/*
 * Strawberry Music Player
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

#include <QMutex>
#include <QList>
#include <QString>
#include <QStringList>

#include "core/logging.h"
#include "settings/settings.h"

#include "lyricsprovider.h"
#include "lyricsproviders.h"

#include "constants/lyricssettings.h"

int LyricsProviders::NextOrderId = 0;

LyricsProviders::LyricsProviders(QObject *parent) : QObject(parent), next_id_(0) {

  setObjectName(QLatin1String(QObject::metaObject()->className()));

}

LyricsProviders::~LyricsProviders() {

  while (!lyrics_providers_.isEmpty()) {
    delete lyrics_providers_.constBegin().key();
  }

}

// The saved order has all providers, and the enabled providers are saved separately.
// Settings saved by previous versions only have the enabled providers, and new providers are not in the saved order, so the remaining providers are added last.
void LyricsProviders::ReloadSettings() {

  QList<LyricsProvider*> old_providers = List();
  std::stable_sort(old_providers.begin(), old_providers.end(), ProviderCompareOrder);

  QStringList default_providers_enabled;
  for (LyricsProvider *provider : std::as_const(old_providers)) {
    provider->ReloadSettings();
    if (provider->is_enabled()) default_providers_enabled << provider->name();  // clazy:exclude=reserve-candidates
  }

  Settings s;
  s.beginGroup(LyricsSettings::kSettingsGroup);
  const QStringList providers_enabled = s.value(LyricsSettings::kProviders, default_providers_enabled).toStringList();
  const QStringList providers_order = s.value(LyricsSettings::kProvidersOrder).toStringList();
  s.endGroup();

  QList<LyricsProvider*> new_providers;
  new_providers.reserve(old_providers.count());
  const QStringList names = providers_order + providers_enabled;
  for (const QString &name : names) {
    LyricsProvider *provider = ProviderByName(name);
    if (provider && !new_providers.contains(provider)) new_providers << provider;
  }
  for (LyricsProvider *provider : std::as_const(old_providers)) {
    if (!new_providers.contains(provider)) new_providers << provider;
  }

  int i = 0;
  for (LyricsProvider *provider : std::as_const(new_providers)) {
    provider->set_enabled(providers_enabled.contains(provider->name()));
    provider->set_order(++i);
  }

}

bool LyricsProviders::ProviderCompareOrder(LyricsProvider *a, LyricsProvider *b) {
  return a->order() < b->order();
}

LyricsProvider *LyricsProviders::ProviderByName(const QString &name) const {

  const QList<LyricsProvider*> providers = lyrics_providers_.keys();
  for (LyricsProvider *provider : providers) {
    if (provider->name() == name) return provider;
  }
  return nullptr;

}

void LyricsProviders::AddProvider(LyricsProvider *provider) {

  {
    QMutexLocker locker(&mutex_);
    lyrics_providers_.insert(provider, provider->name());
    QObject::connect(provider, &LyricsProvider::destroyed, this, [this, provider]() { RemoveProvider(provider); });
  }

  provider->set_order(++NextOrderId);

  qLog(Debug) << "Registered lyrics provider" << provider->name();

}

void LyricsProviders::RemoveProvider(LyricsProvider *provider) {

  if (!provider) return;

  // It's not safe to dereference provider at this point because it might have already been destroyed.

  QString name;

  {
    QMutexLocker locker(&mutex_);
    name = lyrics_providers_.take(provider);
  }

  if (name.isNull()) {
    qLog(Debug) << "Tried to remove a lyrics provider that was not registered";
  }
  else {
    qLog(Debug) << "Unregistered lyrics provider" << name;
  }

}

int LyricsProviders::NextId() { return next_id_.fetch_add(1, std::memory_order_relaxed); }
