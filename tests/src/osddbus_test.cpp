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

#include <memory>

#include "gtest_include.h"

#include <QApplication>
#include <QGuiApplication>
#include <QCoreApplication>
#include <QWidget>
#include <QLabel>
#include <QList>
#include <QString>
#include <QStringList>
#include <QImage>
#include <QStandardPaths>
#include <QVariant>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVirtualObject>
#include <QTest>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "settings/settings.h"
#include "constants/notificationssettings.h"
#include "systemtrayicon/qtsystemtrayicon.h"
#include "osd/osddbus.h"
#include "osd/osdpretty.h"

#include "privatesessionbus.h"

using namespace Qt::Literals::StringLiterals;

namespace {

constexpr char kNotificationsService[] = "org.freedesktop.Notifications";
constexpr char kNotificationsPath[] = "/org/freedesktop/Notifications";

// A notification server which records the notifications, and the ID of the notification each one replaces.
class FakeNotifications : public QDBusVirtualObject {
 public:
  QStringList bodies;
  QList<uint> replaces_ids;
  uint last_id = 0;
  QStringList capabilities = QStringList() << u"body"_s << u"body-markup"_s;
  int capabilities_requests = 0;
  // The error which is sent for each notification, when it's not empty.
  QString notify_error;

  QString introspect(const QString &path) const override {

    Q_UNUSED(path)
    return QString();

  }

  bool handleMessage(const QDBusMessage &message, const QDBusConnection &connection) override {

    if (message.member() == "GetServerInformation"_L1) {
      connection.send(message.createReply(QVariantList() << u"Fake"_s << u"Strawberry"_s << u"1.0"_s << u"1.2"_s));
    }
    else if (message.member() == "GetCapabilities"_L1) {
      ++capabilities_requests;
      connection.send(message.createReply(QVariant(capabilities)));
    }
    else if (message.member() == "Notify"_L1 && !notify_error.isEmpty()) {
      connection.send(message.createErrorReply(notify_error, u"The notification can't be shown"_s));
    }
    else if (message.member() == "Notify"_L1) {
      const uint replaces_id = message.arguments().value(1).toUInt();
      bodies << message.arguments().value(4).toString();
      replaces_ids << replaces_id;
      const uint id = replaces_id != 0 ? replaces_id : ++last_id;
      connection.send(message.createReply(QVariant(id)));
    }
    else {
      connection.send(message.createErrorReply(u"org.freedesktop.DBus.Error.UnknownMethod"_s, u"No such method"_s));
    }

    return true;

  }
};

// Returns the text of the message label of the pretty OSD.
QString PrettyOSDMessage() {

  const QList<QWidget*> widgets = QApplication::topLevelWidgets();
  for (QWidget *widget : widgets) {
    if (OSDPretty *osd_pretty = qobject_cast<OSDPretty*>(widget)) {
      if (QLabel *label = osd_pretty->findChild<QLabel*>(u"message"_s)) {
        return label->text();
      }
    }
  }

  return QString();

}

class OSDDBusTest : public ::testing::Test {
 protected:
  void SetUp() override {

    Settings s;
    s.beginGroup(OSDSettings::kSettingsGroup);
    s.setValue(OSDSettings::kType, static_cast<int>(OSDSettings::Type::Native));
    s.setValue(OSDSettings::kShowOnVolumeChange, true);
    s.endGroup();

  }

  void TearDown() override {

    Settings s;
    s.remove(QLatin1String(OSDSettings::kSettingsGroup));

  }
};

// Regression test: native notifications were always supported, so without a notification server every notification was lost.
// Without a notification server, the notifications are shown with the pretty OSD, and with native notifications again when a notification server is started.
TEST_F(OSDDBusTest, FallsBackWithoutNotificationServer) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  QDBusConnection session_bus = QDBusConnection::sessionBus();
  ASSERT_TRUE(session_bus.isConnected());

  OSDDBus osd{SharedPtr<SystemTrayIconInterface>()};
  if (!osd.SupportsOSDPretty()) GTEST_SKIP() << "Needs the pretty OSD to fall back to.";
  osd.ReloadSettings();

  ASSERT_TRUE(QTest::qWaitFor([&osd]() { return !osd.SupportsNativeNotifications(); }));
  EXPECT_FALSE(osd.IsTypeSupported(OSDSettings::Type::Native));
  EXPECT_EQ(OSDSettings::Type::Pretty, osd.GetSupportedType());

  osd.VolumeChanged(50);
  EXPECT_EQ(u"Volume 50%"_s, PrettyOSDMessage());

  FakeNotifications fake_notifications;
  ASSERT_TRUE(session_bus.registerVirtualObject(QLatin1String(kNotificationsPath), &fake_notifications));
  ASSERT_TRUE(session_bus.registerService(QLatin1String(kNotificationsService)));

  ASSERT_TRUE(QTest::qWaitFor([&osd]() { return osd.SupportsNativeNotifications(); }));

  osd.VolumeChanged(60);
  ASSERT_TRUE(QTest::qWaitFor([&fake_notifications]() { return !fake_notifications.bodies.isEmpty(); }));
  EXPECT_EQ(QStringList() << u"Volume 60%"_s, fake_notifications.bodies);
  EXPECT_EQ(u"Volume 50%"_s, PrettyOSDMessage());

  session_bus.unregisterService(QLatin1String(kNotificationsService));
  session_bus.unregisterObject(QLatin1String(kNotificationsPath));

}

// Regression test: only an unknown service was taken for a missing notification server, so when the notification server could not be started, every notification was lost.
TEST_F(OSDDBusTest, FallsBackWhenNotificationServerCantBeStarted) {

  if (!OnPrivateSessionBus()) {
    const QString false_program = QStandardPaths::findExecutable(u"false"_s);
    if (false_program.isEmpty()) GTEST_SKIP() << "Needs a program which fails to start the notification server with.";
    RunOnPrivateSessionBus("[D-BUS Service]\nName=org.freedesktop.Notifications\nExec=" + false_program.toUtf8() + "\n");
    return;
  }

  OSDDBus osd{SharedPtr<SystemTrayIconInterface>()};
  if (!osd.SupportsOSDPretty()) GTEST_SKIP() << "Needs the pretty OSD to fall back to.";
  osd.ReloadSettings();

  ASSERT_TRUE(QTest::qWaitFor([&osd]() { return !osd.SupportsNativeNotifications(); }));

  osd.VolumeChanged(50);
  EXPECT_EQ(u"Volume 50%"_s, PrettyOSDMessage());

}

// Regression test: without a session bus the calls to the notification server are never finished, so every notification was lost.
TEST_F(OSDDBusTest, FallsBackWithoutSessionBus) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  // The session bus is connected when it's used the first time.
  qputenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent/strawberry-test-bus");
  if (QDBusConnection::sessionBus().isConnected()) GTEST_SKIP() << "The session bus is already connected.";

  OSDDBus osd{SharedPtr<SystemTrayIconInterface>()};
  if (!osd.SupportsOSDPretty()) GTEST_SKIP() << "Needs the pretty OSD to fall back to.";
  osd.ReloadSettings();
  EXPECT_FALSE(osd.SupportsNativeNotifications());

  osd.VolumeChanged(50);
  EXPECT_EQ(u"Volume 50%"_s, PrettyOSDMessage());

}

// Regression test: tray popups were always supported, so without a system tray, or when the tray icon was hidden, every notification was lost.
TEST_F(OSDDBusTest, FallsBackFromTrayPopupsWithoutVisibleTrayIcon) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  Settings s;
  s.beginGroup(OSDSettings::kSettingsGroup);
  s.setValue(OSDSettings::kType, static_cast<int>(OSDSettings::Type::TrayPopup));
  s.endGroup();
  s.sync();

  QDBusConnection session_bus = QDBusConnection::sessionBus();
  ASSERT_TRUE(session_bus.isConnected());

  FakeNotifications fake_notifications;
  ASSERT_TRUE(session_bus.registerVirtualObject(QLatin1String(kNotificationsPath), &fake_notifications));
  ASSERT_TRUE(session_bus.registerService(QLatin1String(kNotificationsService)));

  // The icon is not shown.
  const SharedPtr<SystemTrayIconInterface> tray_icon = std::make_shared<QtSystemTrayIcon>();
  OSDDBus osd(tray_icon);
  osd.ReloadSettings();
  EXPECT_FALSE(osd.SupportsTrayPopups());

  osd.VolumeChanged(50);
  ASSERT_TRUE(QTest::qWaitFor([&fake_notifications]() { return !fake_notifications.bodies.isEmpty(); }));
  EXPECT_EQ(QStringList() << u"Volume 50%"_s, fake_notifications.bodies);

  session_bus.unregisterService(QLatin1String(kNotificationsService));
  session_bus.unregisterObject(QLatin1String(kNotificationsPath));

}

// The type of notification is used again when it's supported later, like when the system tray is started after Strawberry, without reloading the settings.
TEST_F(OSDDBusTest, TypeIsUsedWhenItsSupportedLater) {

  class LaterSupportedOSD : public OSDBase {
   public:
    LaterSupportedOSD() : OSDBase(SharedPtr<SystemTrayIconInterface>()) {}
    bool SupportsNativeNotifications() const override { return supported_; }
    bool SupportsOSDPretty() const override { return true; }
    bool supported_ = false;
    QString message_;

   private:
    void ShowMessageNative(const QString &summary, const QString &message, const QString &icon, const QImage &image) override {
      Q_UNUSED(summary)
      Q_UNUSED(icon)
      Q_UNUSED(image)
      message_ = message;
    }
  };

  LaterSupportedOSD osd;
  osd.ReloadSettings();
  osd.VolumeChanged(50);
  EXPECT_TRUE(osd.message_.isEmpty());
  EXPECT_EQ(u"Volume 50%"_s, PrettyOSDMessage());

  osd.supported_ = true;
  osd.VolumeChanged(60);
  EXPECT_EQ(u"Volume 60%"_s, osd.message_);
  EXPECT_EQ(u"Volume 50%"_s, PrettyOSDMessage());

  osd.supported_ = false;
  osd.VolumeChanged(70);
  EXPECT_EQ(u"Volume 60%"_s, osd.message_);
  EXPECT_EQ(u"Volume 70%"_s, PrettyOSDMessage());

}

// After an error, native notifications are still supported while the notification server is running, but not when it's gone.
TEST_F(OSDDBusTest, FallsBackAfterErrorOnlyWhenNotificationServerIsGone) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  QDBusConnection session_bus = QDBusConnection::sessionBus();
  ASSERT_TRUE(session_bus.isConnected());

  FakeNotifications fake_notifications;
  ASSERT_TRUE(session_bus.registerVirtualObject(QLatin1String(kNotificationsPath), &fake_notifications));
  ASSERT_TRUE(session_bus.registerService(QLatin1String(kNotificationsService)));

  OSDDBus osd{SharedPtr<SystemTrayIconInterface>()};
  if (!osd.SupportsOSDPretty()) GTEST_SKIP() << "Needs the pretty OSD to fall back to.";
  osd.ReloadSettings();

  fake_notifications.notify_error = u"org.freedesktop.DBus.Error.NoReply"_s;
  osd.VolumeChanged(50);
  QTest::qWait(200);
  EXPECT_TRUE(osd.SupportsNativeNotifications());

  fake_notifications.notify_error.clear();
  osd.VolumeChanged(60);
  ASSERT_TRUE(QTest::qWaitFor([&fake_notifications]() { return !fake_notifications.bodies.isEmpty(); }));
  EXPECT_EQ(QStringList() << u"Volume 60%"_s, fake_notifications.bodies);
  EXPECT_TRUE(osd.SupportsNativeNotifications());
  QTest::qWait(100);

  session_bus.unregisterService(QLatin1String(kNotificationsService));
  osd.VolumeChanged(70);
  ASSERT_TRUE(QTest::qWaitFor([&osd]() { return !osd.SupportsNativeNotifications(); }));

  osd.VolumeChanged(80);
  EXPECT_EQ(u"Volume 80%"_s, PrettyOSDMessage());

  session_bus.unregisterObject(QLatin1String(kNotificationsPath));

}

// With a notification server, native notifications are supported.
TEST_F(OSDDBusTest, NativeWithNotificationServer) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  QDBusConnection session_bus = QDBusConnection::sessionBus();
  ASSERT_TRUE(session_bus.isConnected());

  FakeNotifications fake_notifications;
  ASSERT_TRUE(session_bus.registerVirtualObject(QLatin1String(kNotificationsPath), &fake_notifications));
  ASSERT_TRUE(session_bus.registerService(QLatin1String(kNotificationsService)));

  OSDDBus osd{SharedPtr<SystemTrayIconInterface>()};
  osd.ReloadSettings();

  osd.VolumeChanged(50);
  ASSERT_TRUE(QTest::qWaitFor([&fake_notifications]() { return !fake_notifications.bodies.isEmpty(); }));
  EXPECT_EQ(QStringList() << u"Volume 50%"_s, fake_notifications.bodies);
  EXPECT_TRUE(osd.SupportsNativeNotifications());

  session_bus.unregisterService(QLatin1String(kNotificationsService));
  session_bus.unregisterObject(QLatin1String(kNotificationsPath));

}

// Regression test: notifications shown before the ID of the first notification was received didn't replace it, so dragging the volume slider opened a notification for each step.
TEST_F(OSDDBusTest, NotificationsWhileSendingReplaceNotification) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  QDBusConnection session_bus = QDBusConnection::sessionBus();
  ASSERT_TRUE(session_bus.isConnected());

  FakeNotifications fake_notifications;
  ASSERT_TRUE(session_bus.registerVirtualObject(QLatin1String(kNotificationsPath), &fake_notifications));
  ASSERT_TRUE(session_bus.registerService(QLatin1String(kNotificationsService)));

  OSDDBus osd{SharedPtr<SystemTrayIconInterface>()};
  osd.ReloadSettings();

  // The volume changes faster than the notification server replies, like when dragging the volume slider.
  for (uint volume = 1; volume <= 10; ++volume) {
    osd.VolumeChanged(volume);
  }

  ASSERT_TRUE(QTest::qWaitFor([&fake_notifications]() { return fake_notifications.bodies.count() >= 2; }));
  QTest::qWait(200);

  // The first notification is sent, and the last one replaces it when its ID is received.
  EXPECT_EQ(QStringList() << u"Volume 1%"_s << u"Volume 10%"_s, fake_notifications.bodies);
  EXPECT_EQ(QList<uint>() << 0 << 1, fake_notifications.replaces_ids);

  session_bus.unregisterService(QLatin1String(kNotificationsService));
  session_bus.unregisterObject(QLatin1String(kNotificationsPath));

}

Song MarkupSong() {

  Song song;
  song.Init(u"<i>Title</i>"_s, u"Artist"_s, u"Album & Co"_s, 123);
  return song;

}

// Regression test: the message was always escaped as markup, so a notification server without markup showed the escaped text and the line breaks as tags.
TEST_F(OSDDBusTest, MessageIsPlainTextWithoutBodyMarkup) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  QDBusConnection session_bus = QDBusConnection::sessionBus();
  ASSERT_TRUE(session_bus.isConnected());

  FakeNotifications fake_notifications;
  fake_notifications.capabilities = QStringList() << u"body"_s;
  ASSERT_TRUE(session_bus.registerVirtualObject(QLatin1String(kNotificationsPath), &fake_notifications));
  ASSERT_TRUE(session_bus.registerService(QLatin1String(kNotificationsService)));

  OSDDBus osd{SharedPtr<SystemTrayIconInterface>()};
  osd.ReloadSettings();
  ASSERT_TRUE(QTest::qWaitFor([&osd]() { return !osd.NativeNotificationsSupportMarkup(); }));

  osd.ShowPreview(OSDSettings::Type::Native, u"%artist%"_s, u"%album%%newline%%title%"_s, MarkupSong());
  ASSERT_TRUE(QTest::qWaitFor([&fake_notifications]() { return !fake_notifications.bodies.isEmpty(); }));
  EXPECT_EQ(u"Album & Co\n<i>Title</i>"_s, fake_notifications.bodies.constLast());

  osd.VolumeChanged(50);
  ASSERT_TRUE(QTest::qWaitFor([&fake_notifications]() { return fake_notifications.bodies.count() == 2; }));
  EXPECT_EQ(u"Volume 50%"_s, fake_notifications.bodies.constLast());

  session_bus.unregisterService(QLatin1String(kNotificationsService));
  session_bus.unregisterObject(QLatin1String(kNotificationsPath));

}

// A notification server with markup gets the escaped message.
TEST_F(OSDDBusTest, MessageIsEscapedWithBodyMarkup) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  QDBusConnection session_bus = QDBusConnection::sessionBus();
  ASSERT_TRUE(session_bus.isConnected());

  FakeNotifications fake_notifications;
  ASSERT_TRUE(session_bus.registerVirtualObject(QLatin1String(kNotificationsPath), &fake_notifications));
  ASSERT_TRUE(session_bus.registerService(QLatin1String(kNotificationsService)));

  OSDDBus osd{SharedPtr<SystemTrayIconInterface>()};
  osd.ReloadSettings();
  ASSERT_TRUE(QTest::qWaitFor([&fake_notifications]() { return fake_notifications.capabilities_requests > 0; }));
  // The reply is received by the OSD after the fake notification server sent it.
  QTest::qWait(100);
  EXPECT_TRUE(osd.NativeNotificationsSupportMarkup());

  osd.ShowPreview(OSDSettings::Type::Native, u"%artist%"_s, u"%album%%newline%%title%"_s, MarkupSong());
  ASSERT_TRUE(QTest::qWaitFor([&fake_notifications]() { return !fake_notifications.bodies.isEmpty(); }));
  EXPECT_EQ(u"Album &amp; Co<br />&lt;i&gt;Title&lt;/i&gt;"_s, fake_notifications.bodies.constLast());

  session_bus.unregisterService(QLatin1String(kNotificationsService));
  session_bus.unregisterObject(QLatin1String(kNotificationsPath));

}

}  // namespace
