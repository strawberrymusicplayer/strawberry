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

#import <UserNotifications/UserNotifications.h>

#include "config.h"

#include <QByteArray>
#include <QString>
#include <QPointer>
#include <QMetaObject>
#include <QCoreApplication>
#include <QGuiApplication>

#include "includes/scoped_nsobject.h"

#include "core/logging.h"

#include "osdmac.h"

namespace {

bool NotificationCenterSupported() {
  return [UNUserNotificationCenter currentNotificationCenter] != nil;
}

}  // namespace

OSDMac::OSDMac(const SharedPtr<SystemTrayIcon> tray_icon, QObject *parent) : OSDBase(tray_icon, parent), authorized_(true) {

  // Notifications are allowed until the authorization is known, the user is asked to allow them at startup.
  CheckAuthorization();

  // Check again when Strawberry is activated, notifications can be allowed or denied in the system settings meanwhile.
  QObject::connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this](const Qt::ApplicationState state) {
    if (state == Qt::ApplicationActive) CheckAuthorization();
  });

}

OSDMac::~OSDMac() = default;

void OSDMac::CheckAuthorization() {

  if (!NotificationCenterSupported()) return;

  // The completion handler is called on another thread, the result is handled on the main thread, when this still exists.
  const QPointer<OSDMac> osd(this);
  [[UNUserNotificationCenter currentNotificationCenter] getNotificationSettingsWithCompletionHandler:^(UNNotificationSettings *settings) {
    const bool denied = settings.authorizationStatus == UNAuthorizationStatusDenied;
    QMetaObject::invokeMethod(qApp, [osd, denied]() {
      if (osd) osd->SetAuthorized(!denied);
    }, Qt::QueuedConnection);
  }];

}

void OSDMac::SetAuthorized(const bool authorized) {

  if (authorized == authorized_) return;

  authorized_ = authorized;
  if (authorized) {
    qLog(Info) << "Notifications are allowed, native notifications are supported again.";
  }
  else {
    qLog(Error) << "Notifications are not allowed in the system settings, native notifications are not supported.";
  }
  UpdateType();

}

bool OSDMac::SupportsNativeNotifications() const {
  return NotificationCenterSupported() && authorized_;
}

bool OSDMac::SupportsTrayPopups() const { return false; }

void OSDMac::ShowMessageNative(const QString &summary, const QString &message, const QString &icon, const QImage &image) {

  Q_UNUSED(icon);
  Q_UNUSED(image);

  if (NotificationCenterSupported()) {
    scoped_nsobject<NSString> mac_message([[NSString alloc] initWithUTF8String:message.toUtf8().constData()]);
    scoped_nsobject<NSString> mac_summary([[NSString alloc] initWithUTF8String:summary.toUtf8().constData()]);

    scoped_nsobject<UNMutableNotificationContent> content([[UNMutableNotificationContent alloc] init]);
    [content setTitle:mac_summary.get()];
    [content setSubtitle:mac_message.get()];

    UNNotificationRequest *request = [UNNotificationRequest requestWithIdentifier:[[NSUUID UUID] UUIDString] content:content.get() trigger:nil];

    // The completion handler is called on another thread, a notification which is not allowed is handled on the main thread, when this still exists.
    const QPointer<OSDMac> osd(this);
    [[UNUserNotificationCenter currentNotificationCenter] addNotificationRequest:request withCompletionHandler:^(NSError *error) {
      if (error) {
        qLog(Warning) << "Failed to deliver notification:" << QString::fromNSString(error.localizedDescription);
        if ([error.domain isEqualToString:UNErrorDomain] && error.code == UNErrorCodeNotificationsNotAllowed) {
          QMetaObject::invokeMethod(qApp, [osd]() {
            if (osd) osd->SetAuthorized(false);
          }, Qt::QueuedConnection);
        }
      }
    }];
  }

}
