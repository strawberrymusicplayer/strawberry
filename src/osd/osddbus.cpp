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

#include <memory>

#include <QtGlobal>
#include <QObject>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QByteArray>
#include <QDateTime>
#include <QVariant>
#include <QString>
#include <QStringList>
#include <QImage>
#include <QVersionNumber>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusError>
#include <QDBusPendingCall>
#include <QDBusPendingReply>
#include <QDBusPendingCallWatcher>
#include <QDBusServiceWatcher>

#include "includes/scoped_ptr.h"
#include "core/logging.h"
#include "osddbus.h"

#include "notification.h"

using std::make_unique;
using namespace Qt::Literals::StringLiterals;

namespace {
constexpr int kMaxImageHeight = 100;
}  // namespace

QDBusArgument &operator<<(QDBusArgument &arg, const QImage &image) {

  if (image.isNull()) {
    // Sometimes this gets called with a null QImage for no obvious reason.
    arg.beginStructure();
    arg << 0 << 0 << 0 << false << 0 << 0 << QByteArray();
    arg.endStructure();
    return arg;
  }

  // Only larger images are scaled down, a smaller image is scaled by the notification server.
  QImage i = image.height() > kMaxImageHeight ? image.scaledToHeight(kMaxImageHeight, Qt::SmoothTransformation) : image;

  // The notification specification uses non-premultiplied RGBA bytes with 8 bits per sample, which is Format_RGBA8888 on all byte orders.
  i.convertTo(QImage::Format_RGBA8888);

  arg.beginStructure();
  arg << static_cast<qint32>(i.width());
  arg << static_cast<qint32>(i.height());
  arg << static_cast<qint32>(i.bytesPerLine());
  arg << true;
  arg << static_cast<qint32>(8);
  arg << static_cast<qint32>(4);
  arg << QByteArray(reinterpret_cast<const char*>(i.constBits()), i.sizeInBytes());
  arg.endStructure();

  return arg;

}

const QDBusArgument &operator>>(const QDBusArgument &arg, QImage &image) {

  Q_UNUSED(image);

  // This is needed to link but shouldn't be called.
  Q_ASSERT(0);
  return arg;

}

OSDDBus::OSDDBus(const SharedPtr<SystemTrayIcon> tray_icon, QObject *parent)
    : OSDBase(tray_icon, parent),
      service_watcher_(nullptr),
      server_available_(true),
      body_markup_(true),
      version_(1, 1),
      notification_id_(0),
      notification_pending_(false) {

  Init();

}

OSDDBus::~OSDDBus() = default;

// Without a session bus there is no notification server, and the calls are never finished, so they are not made.
void OSDDBus::Init() {

  if (!QDBusConnection::sessionBus().isConnected()) {
    SetServerAvailable(false);
    return;
  }

  // The interface is not checked with isValid(), which is false until the notification server owns the service, also when it's started by D-Bus activation with the first call.
  // A notification server which can't be reached is reported when the server information is received.
  interface_ = make_unique<OrgFreedesktopNotificationsInterface>(QString::fromUtf8(OrgFreedesktopNotificationsInterface::staticInterfaceName()), u"/org/freedesktop/Notifications"_s, QDBusConnection::sessionBus());

  // Native notifications are supported again when a notification server is started after it was not available.
  service_watcher_ = new QDBusServiceWatcher(QString::fromUtf8(OrgFreedesktopNotificationsInterface::staticInterfaceName()), QDBusConnection::sessionBus(), QDBusServiceWatcher::WatchForRegistration, this);
  QObject::connect(service_watcher_, &QDBusServiceWatcher::serviceRegistered, this, &OSDDBus::ServiceRegistered);

  RequestServerInformation();

}

void OSDDBus::RequestServerInformation() {

  // The server information is requested asynchronously, since this is created at startup, version 1.1 of the specification is used until it's received.
  // The default timeout is used, the notification server can be started by D-Bus activation first.
  QDBusPendingCallWatcher *watcher = new QDBusPendingCallWatcher(interface_->GetServerInformation(), this);
  QObject::connect(watcher, &QDBusPendingCallWatcher::finished, this, &OSDDBus::GetServerInformationFinished);

  QDBusPendingCallWatcher *capabilities_watcher = new QDBusPendingCallWatcher(interface_->GetCapabilities(), this);
  QObject::connect(capabilities_watcher, &QDBusPendingCallWatcher::finished, this, &OSDDBus::GetCapabilitiesFinished);

}

void OSDDBus::GetCapabilitiesFinished(QDBusPendingCallWatcher *watcher) {

  watcher->deleteLater();

  const QDBusPendingReply<QStringList> reply = *watcher;
  if (reply.isError()) {
    qLog(Error) << "Could not retrieve notification server capabilities." << reply.error();
    return;
  }

  body_markup_ = reply.value().contains(u"body-markup"_s);
  if (!body_markup_) {
    qLog(Debug) << "The notification server doesn't support markup, the message is sent as plain text.";
  }

}

bool OSDDBus::NativeNotificationsSupportMarkup() const { return body_markup_; }

// Used when a call failed, the error depends on why there is no notification server, like when it can't be started by D-Bus activation.
// A notification server which is running can still show notifications after an error, like when it was slow to reply.
bool OSDDBus::IsServerRunning() {

  const QDBusConnectionInterface *bus_interface = QDBusConnection::sessionBus().interface();
  return bus_interface && bus_interface->isServiceRegistered(QString::fromUtf8(OrgFreedesktopNotificationsInterface::staticInterfaceName())).value();

}

void OSDDBus::SetServerAvailable(const bool available) {

  if (available == server_available_) return;

  server_available_ = available;
  if (available) {
    qLog(Info) << "A notification server is available, native notifications are supported again.";
  }
  else {
    qLog(Error) << "No notification server is available, native notifications are not supported.";
  }
  UpdateType();

}

void OSDDBus::ServiceRegistered() {

  SetServerAvailable(true);
  RequestServerInformation();

}

void OSDDBus::GetServerInformationFinished(QDBusPendingCallWatcher *watcher) {

  watcher->deleteLater();

  const QDBusPendingReply<QString, QString, QString, QString> reply = *watcher;
  if (reply.isError()) {
    qLog(Error) << "Could not retrieve notification server information." << reply.error();
    if (!IsServerRunning()) SetServerAvailable(false);
    return;
  }

  const QVersionNumber spec_version = QVersionNumber::fromString(reply.argumentAt<3>());
  if (spec_version.isNull()) {
    qLog(Error) << "Invalid notification specification version" << reply.argumentAt<3>();
    return;
  }

  version_ = spec_version;

}

bool OSDDBus::SupportsNativeNotifications() const { return server_available_; }

bool OSDDBus::SupportsTrayPopups() const { return true; }

void OSDDBus::ShowMessageNative(const QString &summary, const QString &message, const QString &icon, const QImage &image) {

  if (!interface_) return;

  // While a notification is sent, its ID is not known yet, so another notification would not replace it, but open another one, like for each step when dragging the volume slider.
  // Only the last notification is sent when the ID is received.
  if (notification_pending_) {
    queued_notification_ = Notification { summary, message, icon, image };
    return;
  }

  SendNotification(Notification { summary, message, icon, image });

}

void OSDDBus::SendNotification(const Notification &notification) {

  const QImage &image = notification.image;

  QVariantMap hints;

  if (!image.isNull()) {
    if (version_ >= QVersionNumber(1, 2)) {
      hints[u"image-data"_s] = QVariant(image);
    }
    else if (version_ >= QVersionNumber(1, 1)) {
      hints[u"image_data"_s] = QVariant(image);
    }
    else {
      hints[u"icon_data"_s] = QVariant(image);
    }
  }

  hints[u"transient"_s] = QVariant(true);
  // Lets the notification server show the name and icon of the application, and use the notification settings for it.
  hints[u"desktop-entry"_s] = QVariant(QGuiApplication::desktopFileName());

  quint64 id = 0;
  if (last_notification_time_.secsTo(QDateTime::currentDateTime()) * 1000 < timeout_msec()) {
    // Reuse the existing popup if it's still open.  The reason we don't always
    // reuse the popup is because the notification daemon on KDE4 won't re-show the bubble if it's already gone to the tray.  See issue #118
    id = notification_id_;
  }

  notification_pending_ = true;
  QDBusPendingReply<uint> reply = interface_->Notify(QCoreApplication::applicationName(), id, notification.icon, notification.summary, notification.message, QStringList(), hints, timeout_msec());
  QDBusPendingCallWatcher *watcher = new QDBusPendingCallWatcher(reply, this);
  QObject::connect(watcher, &QDBusPendingCallWatcher::finished, this, &OSDDBus::CallFinished);

}

void OSDDBus::CallFinished(QDBusPendingCallWatcher *watcher) {

  watcher->deleteLater();

  notification_pending_ = false;

  const QDBusPendingReply<uint> reply = *watcher;
  if (reply.isError()) {
    qLog(Warning) << "Error sending notification" << reply.error().name();
    if (!IsServerRunning()) {
      // The notification can't be sent either.
      queued_notification_.reset();
      SetServerAvailable(false);
      return;
    }
  }
  else {
    const uint id = reply.value();
    if (id != 0) {
      notification_id_ = id;
      last_notification_time_ = QDateTime::currentDateTime();
    }
  }

  if (queued_notification_) {
    const Notification notification = *queued_notification_;
    queued_notification_.reset();
    SendNotification(notification);
  }

}
