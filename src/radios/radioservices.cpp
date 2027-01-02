/*
 * Strawberry Music Player
 * Copyright 2021-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <algorithm>
#include <memory>
#include <utility>

#include <QObject>
#include <QSortFilterProxyModel>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/database.h"
#include "models/treesortfilterproxymodel.h"
#include "network/networkaccessmanager.h"
#include "radioservices.h"
#include "radiobackend.h"
#include "radiomodel.h"
#include "radioservice.h"
#include "radiochannel.h"
#include "somafmservice.h"
#include "radioparadiseservice.h"
#include "radiobrowserservice.h"

using std::make_shared;

RadioServices::RadioServices(const SharedPtr<TaskManager> task_manager,
                             const SharedPtr<NetworkAccessManager> network,
                             const SharedPtr<Database> database,
                             const SharedPtr<AlbumCoverLoader> albumcover_loader,
                             QObject *parent)
    : QObject(parent),
      network_(network),
      backend_(nullptr),
      model_(new RadioModel(albumcover_loader, this)),
      sort_model_(new TreeSortFilterProxyModel(this)),
      channels_refresh_(false) {

  backend_ = make_shared<RadioBackend>(database);
  backend_->moveToThread(database->thread());

  QObject::connect(&*backend_, &RadioBackend::NewChannels, this, &RadioServices::GotChannelsFromBackend);

  sort_model_->setSourceModel(model_);
  sort_model_->setSortRole(RadioModel::Role_SortText);
  sort_model_->setDynamicSortFilter(true);
  sort_model_->setSortLocaleAware(true);
  sort_model_->sort(0);

  AddService(new SomaFMService(task_manager, network_, this));
  AddService(new RadioParadiseService(task_manager, network_, this));
  AddService(new RadioBrowserService(task_manager, network_, this));

}

void RadioServices::AddService(RadioService *service) {

  qLog(Debug) << "Adding radio service:" << service->name();
  services_.insert(service->source(), service);

  QObject::connect(service, &RadioService::NewChannels, this, &RadioServices::GotChannelsFromService);
  QObject::connect(service, &RadioService::ChannelsOutdated, this, &RadioServices::ServiceChannelsOutdated);
  QObject::connect(service, &RadioService::destroyed, this, &RadioServices::ServiceDeleted);

}

void RadioServices::RemoveService(RadioService *service) {

  if (!services_.contains(service->source())) return;

  services_.remove(service->source());
  QObject::disconnect(service, nullptr, this, nullptr);

}

void RadioServices::ServiceDeleted() {

  RadioService *service = qobject_cast<RadioService*>(sender());
  if (service) RemoveService(service);

}

RadioService *RadioServices::ServiceBySource(const Song::Source source) const {

  if (services_.contains(source)) return services_.value(source);
  return nullptr;

}

void RadioServices::ReloadSettings() {

  for (RadioService *service : std::as_const(services_)) {
    service->ReloadSettings();
  }

}

void RadioServices::GetChannels() {

  backend_->GetChannelsAsync();

}

void RadioServices::RefreshChannels() {

  // The stored channels are only replaced when a service sends its new channels, so they are kept when a service can't be reached.
  channels_refresh_ = true;

  for (RadioService *service : std::as_const(services_)) {
    service->GetChannels();
  }

}

// The stored channels are loaded first, since the channels of the service are only requested again when it has stored channels.
// Otherwise only the channels of this service would be stored, and the channels of the other services would not be requested when the radio view is shown.
void RadioServices::ServiceChannelsOutdated() {

  const RadioService *service = qobject_cast<RadioService*>(sender());
  if (!service) return;

  outdated_sources_ << service->source();
  backend_->GetChannelsAsync();

}

void RadioServices::GotChannelsFromBackend(const RadioChannelList &channels) {

  const QList<Song::Source> outdated_sources = std::exchange(outdated_sources_, QList<Song::Source>());

  // The backend sends all the stored channels every time a service is refreshed.
  model_->SetChannels(channels);

  if (channels.isEmpty()) {
    // Get the channels from the services when none are stored, only once, so they are not requested again when the services can't be reached.
    if (!channels_refresh_ && outdated_sources.isEmpty()) {
      RefreshChannels();
    }
  }
  else {
    channels_refresh_ = false;
  }

  for (const Song::Source source : outdated_sources) {
    RadioService *service = ServiceBySource(source);
    if (service && std::any_of(channels.constBegin(), channels.constEnd(), [source](const RadioChannel &channel) { return channel.source == source; })) {
      service->GetChannels();
    }
  }

}

void RadioServices::GotChannelsFromService(const RadioChannelList &channels) {

  RadioService *service = qobject_cast<RadioService*>(sender());
  if (!service) return;

  // The services send no channels when getting them failed, then the stored channels of the service are kept.
  if (channels.isEmpty()) return;

  backend_->ReplaceChannelsAsync(service->source(), channels);

}
