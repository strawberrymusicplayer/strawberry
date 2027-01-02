/*
 * Strawberry Music Player
 * Copyright 2026-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QVariant>
#include <QString>
#include <QUrl>
#include <QWidget>
#include <QLabel>
#include <QBoxLayout>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "streaming/streamingservice.h"
#include "streaming/streamingservices.h"
#include "settingsdialog.h"
#include "streamingsettingspage.h"

StreamingSettingsPage::StreamingSettingsPage(SettingsDialog *dialog, const SharedPtr<StreamingServices> streaming_services, const Song::Source source, QWidget *parent)
    : SettingsPage(dialog, parent),
      streaming_services_(streaming_services),
      source_(source),
      service_note_(nullptr) {

  if (streaming_services_) {
    QObject::connect(&*streaming_services_, &StreamingServices::ServiceAdded, this, &StreamingSettingsPage::ServiceAdded);
    QObject::connect(&*streaming_services_, &StreamingServices::ServiceRemoved, this, &StreamingSettingsPage::ServiceRemoved);
  }

}

// Returns the service, or nullptr when it's not running.
SharedPtr<StreamingService> StreamingSettingsPage::streaming_service() const {

  return streaming_services_ ? streaming_services_->ServiceBySource(source_) : SharedPtr<StreamingService>();

}

bool StreamingSettingsPage::service_running() const {

  return streaming_service() != nullptr;

}

// Returns true when the object is the service which is running, a queued signal can still be received from a service which was removed after it was emitted.
bool StreamingSettingsPage::IsRunningService(const QObject *object) const {

  const SharedPtr<StreamingService> service = streaming_service();
  return object && service && object == &*service;

}

// Sets the widgets which use the service, and connects the service if it's running, called by the subclass after its widgets are set up.
void StreamingSettingsPage::InitStreamingService(const QList<QWidget*> &service_widgets) {

  for (QWidget *widget : service_widgets) {
    service_widgets_ << widget;
  }

  // The note is shown above the settings of the page.
  service_note_ = new QLabel(tr("%1 is only running while it's enabled. Enable it and apply the settings to log in or to test the connection.").arg(Song::DescriptionForSource(source_)), this);
  service_note_->setWordWrap(true);
  if (QBoxLayout *box_layout = qobject_cast<QBoxLayout*>(layout())) {
    box_layout->insertWidget(0, service_note_);
  }

  if (const SharedPtr<StreamingService> service = streaming_service()) {
    ConnectService(&*service);
  }

  UpdateServiceWidgets();

}

// Enables the widgets which use the service when it's running, for the subclass when it enabled them itself.
void StreamingSettingsPage::UpdateServiceWidgets() {

  const bool running = service_running();
  for (const QPointer<QWidget> &widget : std::as_const(service_widgets_)) {
    if (widget) widget->setEnabled(running);
  }
  if (service_note_) service_note_->setVisible(!running);

}

// Returns the value to save for the server URL, the text is saved when it's not a valid URL, so it can be corrected later, the service reads it as an invalid URL.
QVariant StreamingSettingsPage::ServerUrlValue(const QUrl &server_url, const QString &text) {
  return server_url.isValid() ? QVariant(server_url) : QVariant(text);
}

void StreamingSettingsPage::ServiceAdded(const SharedPtr<StreamingService> service) {

  if (!service || service->source() != source_) return;

  ConnectService(&*service);
  UpdateServiceWidgets();
  ServiceChanged();

}

void StreamingSettingsPage::ServiceRemoved(const SharedPtr<StreamingService> service) {

  if (!service || service->source() != source_) return;

  QObject::disconnect(&*service, nullptr, this, nullptr);
  UpdateServiceWidgets();
  ServiceChanged();

}
