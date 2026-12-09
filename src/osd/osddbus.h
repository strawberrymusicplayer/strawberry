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

#ifndef OSDDBUS_H
#define OSDDBUS_H

#include "config.h"

#include <optional>

#include <QtGlobal>
#include <QObject>
#include <QString>
#include <QDateTime>
#include <QImage>
#include <QDBusPendingCall>
#include <QDBusArgument>
#include <QVersionNumber>

#include "includes/scoped_ptr.h"
#include "osdbase.h"

class OrgFreedesktopNotificationsInterface;
class QDBusPendingCallWatcher;
class QDBusServiceWatcher;
class QDBusError;

class SystemTrayIcon;

class OSDDBus : public OSDBase {
  Q_OBJECT

 public:
  explicit OSDDBus(const SharedPtr<SystemTrayIcon> tray_icon, QObject *parent = nullptr);
  ~OSDDBus() override;

  bool SupportsNativeNotifications() const override;
  bool SupportsTrayPopups() const override;
  bool NativeNotificationsSupportMarkup() const override;

 private:
  void Init();
  void RequestServerInformation();
  void ShowMessageNative(const QString &summary, const QString &message, const QString &icon = QString(), const QImage &image = QImage()) override;
  struct Notification {
    QString summary;
    QString message;
    QString icon;
    QImage image;
  };
  void SendNotification(const Notification &notification);
  void SetServerAvailable(const bool available);
  static bool IsServerUnavailableError(const QDBusError &error);

 private Q_SLOTS:
  void GetServerInformationFinished(QDBusPendingCallWatcher *watcher);
  void GetCapabilitiesFinished(QDBusPendingCallWatcher *watcher);
  void CallFinished(QDBusPendingCallWatcher *watcher);
  void ServiceRegistered();

 private:
  ScopedPtr<OrgFreedesktopNotificationsInterface> interface_;
  QDBusServiceWatcher *service_watcher_;
  bool server_available_;
  bool body_markup_;
  QVersionNumber version_;
  uint notification_id_;
  QDateTime last_notification_time_;
  bool notification_pending_;
  std::optional<Notification> queued_notification_;
};

QDBusArgument &operator<<(QDBusArgument &arg, const QImage &image);
const QDBusArgument &operator>>(const QDBusArgument &arg, QImage &image);

#endif  // OSDDBUS_H
