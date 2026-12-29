/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2018-2021, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QObject>
#include <QMap>
#include <QString>

#include "core/logging.h"
#include "core/urlhandlers.h"
#include "core/urlhandler.h"
#include "streamingservices.h"
#include "streamingservice.h"

StreamingServices::StreamingServices(const SharedPtr<UrlHandlers> url_handlers, QObject *parent)
    : QObject(parent),
      url_handlers_(url_handlers),
      exiting_(false) {}

StreamingServices::~StreamingServices() {

  const QList<StreamingServicePtr> services = services_.values() + removed_services_.values();
  for (const StreamingServicePtr &service : services) {
    QObject::disconnect(&*service, nullptr, this, nullptr);
  }

}

void StreamingServices::AddService(StreamingServicePtr service) {

  if (!service || services_.contains(service->source())) return;

  services_.insert(service->source(), service);
  if (service->has_initial_load_settings()) service->InitialLoadSettings();
  else service->ReloadSettings();

  qLog(Debug) << "Added streaming service" << service->name();

  Q_EMIT ServiceAdded(service);

}

// Removes the service, it's released when it has exited, since its collection backends are in the database thread.
void StreamingServices::RemoveService(const Song::Source source) {

  const StreamingServicePtr service = services_.take(source);
  if (!service) return;

  QObject::disconnect(&*service, nullptr, this, nullptr);

  // The URL handler is unregistered now, the service can be kept by its songs in the playlists, and the URL handler of the service which replaces it couldn't be registered.
  if (url_handlers_) {
    UrlHandler *url_handler = url_handlers_->GetUrlHandler(service->url_scheme());
    if (url_handler && url_handler->parent() == &*service) {
      url_handlers_->Unregister(url_handler);
    }
  }

  qLog(Debug) << "Removed streaming service" << service->name();

  Q_EMIT ServiceRemoved(service);

  // The service can be kept by its songs in the playlists, so the requests which update its collection are stopped, the service which replaces it uses the same tables.
  service->ResetArtistsRequest();
  service->ResetAlbumsRequest();
  service->ResetSongsRequest();
  service->CancelSearch();

  removed_services_.insert(&*service, service);
  QObject::connect(&*service, &StreamingService::ExitFinished, this, &StreamingServices::ExitReceived);
  service->Exit();

}

StreamingServicePtr StreamingServices::ServiceBySource(const Song::Source source) const {

  if (services_.contains(source)) return services_.value(source);
  return nullptr;

}

void StreamingServices::ReloadSettings() {

  const QList<StreamingServicePtr> services = services_.values();
  for (StreamingServicePtr service : services) {
    service->ReloadSettings();
  }

}

void StreamingServices::Exit() {

  exiting_ = true;

  // The services which were removed are already exiting.
  const QList<StreamingService*> removed_services = removed_services_.keys();
  wait_for_exit_ << removed_services;

  const QList<StreamingServicePtr> services = services_.values();
  for (StreamingServicePtr service : services) {
    wait_for_exit_ << &*service;
    QObject::connect(&*service, &StreamingService::ExitFinished, this, &StreamingServices::ExitReceived);
    service->Exit();
  }
  if (wait_for_exit_.isEmpty()) Q_EMIT ExitFinished();

}

void StreamingServices::ExitReceived() {

  StreamingService *service = qobject_cast<StreamingService*>(sender());
  QObject::disconnect(service, &StreamingService::ExitFinished, this, &StreamingServices::ExitReceived);

  // A removed service is released when it has exited, not while it's emitting the signal.
  if (removed_services_.contains(service)) {
    const StreamingServicePtr removed_service = removed_services_.take(service);
    QMetaObject::invokeMethod(this, [removed_service]() { Q_UNUSED(removed_service) }, Qt::QueuedConnection);
  }

  // A removed service which exited before the application exits doesn't finish it.
  if (!exiting_) return;

  wait_for_exit_.removeAll(service);
  if (wait_for_exit_.isEmpty()) Q_EMIT ExitFinished();

}
