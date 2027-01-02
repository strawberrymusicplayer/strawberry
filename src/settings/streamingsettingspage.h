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

#ifndef STREAMINGSETTINGSPAGE_H
#define STREAMINGSETTINGSPAGE_H

#include "config.h"

#include <QList>
#include <QPointer>
#include <QVariant>
#include <QString>
#include <QUrl>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "settingspage.h"

class QLabel;
class QWidget;
class SettingsDialog;
class StreamingService;
class StreamingServices;

class StreamingSettingsPage : public SettingsPage {
  Q_OBJECT

 public:
  explicit StreamingSettingsPage(SettingsDialog *dialog, const SharedPtr<StreamingServices> streaming_services, const Song::Source source, QWidget *parent = nullptr);

  SharedPtr<StreamingService> streaming_service() const;
  bool service_running() const;

 protected:
  template<typename T>
  SharedPtr<T> service() const {
    return std::static_pointer_cast<T>(streaming_service());
  }

  bool IsRunningService(const QObject *object) const;

  void InitStreamingService(const QList<QWidget*> &service_widgets);
  void UpdateServiceWidgets();

  static QVariant ServerUrlValue(const QUrl &server_url, const QString &text);

  virtual void ConnectService(StreamingService *service) { Q_UNUSED(service) }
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
