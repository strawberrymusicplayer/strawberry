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

#ifndef STREAMINGSETTINGSPAGE_H
#define STREAMINGSETTINGSPAGE_H

#include "config.h"

#include <QList>
#include <QPointer>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "settingspage.h"

class QLabel;
class QWidget;
class SettingsDialog;
class StreamingService;
class StreamingServices;

// A settings page for a streaming service, which is only running while it's enabled and the settings are applied.
// The widgets which use the service, like the login button, are disabled while it's not running, and a note is shown instead.
class StreamingSettingsPage : public SettingsPage {
  Q_OBJECT

 public:
  explicit StreamingSettingsPage(SettingsDialog *dialog, const SharedPtr<StreamingServices> streaming_services, const Song::Source source, QWidget *parent = nullptr);

  // Returns the service, or nullptr when it's not running.
  SharedPtr<StreamingService> streaming_service() const;
  bool service_running() const;

  // Returns the note shown while the service is not running, for the tests.
  QLabel *service_note() const { return service_note_; }

 protected:
  template<typename T>
  SharedPtr<T> service() const {
    return std::static_pointer_cast<T>(streaming_service());
  }

  // Returns true when the object is the service which is running, a queued signal can still be received from a service which was removed after it was emitted.
  bool IsRunningService(const QObject *object) const;

  // Sets the widgets which use the service, and connects the service if it's running, called by the subclass after its widgets are set up.
  void InitStreamingService(const QList<QWidget*> &service_widgets);
  // Enables the widgets which use the service when it's running, for the subclass when it enabled them itself.
  void UpdateServiceWidgets();

  // Connects the signals of the service to the page, they're disconnected when the service is removed.
  virtual void ConnectService(StreamingService *service) { Q_UNUSED(service) }
  // Called when the service was added or removed, like to update the login state.
  virtual void ServiceChanged() {}

 private Q_SLOTS:
  void ServiceAdded(const SharedPtr<StreamingService> service);
  void ServiceRemoved(const SharedPtr<StreamingService> service);

 private:
  const SharedPtr<StreamingServices> streaming_services_;
  const Song::Source source_;
  QList<QPointer<QWidget>> service_widgets_;
  QLabel *service_note_;
};

#endif  // STREAMINGSETTINGSPAGE_H
