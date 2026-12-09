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

#include "config.h"

#include "gtest_include.h"

#include <QApplication>
#include <QGuiApplication>
#include <QCoreApplication>
#include <QWidget>
#include <QLabel>
#include <QList>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QFile>
#include <QTemporaryDir>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVirtualObject>
#include <QTest>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "core/settings.h"
#include "constants/notificationssettings.h"
#include "osd/osddbus.h"
#include "osd/osdpretty.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// Set in the process which runs the test on the private session bus.
constexpr char kPrivateSessionBusVariable[] = "STRAWBERRY_TEST_PRIVATE_SESSION_BUS";
// The session bus of the process which started the process on the private session bus.
constexpr char kParentSessionBusAddressVariable[] = "STRAWBERRY_TEST_PARENT_SESSION_BUS_ADDRESS";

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

  // The variables can also be inherited from the environment, so the session bus also has to be another session bus than the one of the process which runs the test on the private session bus.
  static bool OnPrivateSessionBus() {

    if (qEnvironmentVariable(kPrivateSessionBusVariable) != "1"_L1 || !qEnvironmentVariableIsSet(kParentSessionBusAddressVariable)) return false;
    const QString session_bus_address = qEnvironmentVariable("DBUS_SESSION_BUS_ADDRESS");
    return !session_bus_address.isEmpty() && session_bus_address != qEnvironmentVariable(kParentSessionBusAddressVariable);

  }

  // The tests register a fake notification server, so they are never run on the session bus of the desktop.
  // The test is run again in a new process with a private session bus instead, which has no services which can be started by D-Bus activation, so no notification server of the desktop is started on it.
  static void RunOnPrivateSessionBus() {

    const QString dbus_run_session = QStandardPaths::findExecutable(u"dbus-run-session"_s);
    if (dbus_run_session.isEmpty()) {
      GTEST_SKIP() << "dbus-run-session is needed to run the test on a private session bus.";
    }

    QTemporaryDir temporary_dir;
    ASSERT_TRUE(temporary_dir.isValid());
    QFile config_file(temporary_dir.filePath(u"session.conf"_s));
    ASSERT_TRUE(config_file.open(QIODevice::WriteOnly));
    // The socket is created in /tmp, like with the default configuration, since the path of a socket can't be long.
    config_file.write(QStringLiteral(
      "<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-BUS Bus Configuration 1.0//EN\" \"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">\n"
      "<busconfig>\n"
      "  <type>session</type>\n"
      "  <listen>unix:tmpdir=/tmp</listen>\n"
      "  <auth>EXTERNAL</auth>\n"
      "  <policy context=\"default\">\n"
      "    <allow send_destination=\"*\" eavesdrop=\"true\"/>\n"
      "    <allow eavesdrop=\"true\"/>\n"
      "    <allow own=\"*\"/>\n"
      "  </policy>\n"
      "</busconfig>\n").toUtf8());
    config_file.close();

    const ::testing::TestInfo *test_info = ::testing::UnitTest::GetInstance()->current_test_info();
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QLatin1String(kPrivateSessionBusVariable), u"1"_s);
    environment.insert(QLatin1String(kParentSessionBusAddressVariable), qEnvironmentVariable("DBUS_SESSION_BUS_ADDRESS"));
    // The test is already selected for this shard, in the child process it's the only test, which would not run in another shard than the first.
    environment.remove(u"GTEST_TOTAL_SHARDS"_s);
    environment.remove(u"GTEST_SHARD_INDEX"_s);
    environment.remove(u"GTEST_REPEAT"_s);
    // The platform is also used in the child process, like when it was given with -platform.
    if (!QGuiApplication::platformName().isEmpty()) {
      environment.insert(u"QT_QPA_PLATFORM"_s, QGuiApplication::platformName());
    }
    QProcess process;
    process.setProcessEnvironment(environment);
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(dbus_run_session, QStringList() << u"--config-file=%1"_s.arg(config_file.fileName()) << u"--"_s << QCoreApplication::applicationFilePath() << u"--gtest_filter=%1.%2"_s.arg(QString::fromUtf8(test_info->test_suite_name()), QString::fromUtf8(test_info->name())));
    ASSERT_TRUE(process.waitForFinished(60000));
    const QByteArray output = process.readAll();
    EXPECT_EQ(QProcess::NormalExit, process.exitStatus()) << output.toStdString();
    EXPECT_EQ(0, process.exitCode()) << output.toStdString();

  }
};

// Regression test: native notifications were always supported, so without a notification server every notification was lost.
// Without a notification server, the notifications are shown with the pretty OSD, and with native notifications again when a notification server is started.
TEST_F(OSDDBusTest, FallsBackWithoutNotificationServer) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  if (!OSDBase::SupportsOSDPretty()) GTEST_SKIP() << "Needs the pretty OSD to fall back to.";

  QDBusConnection session_bus = QDBusConnection::sessionBus();
  ASSERT_TRUE(session_bus.isConnected());

  OSDDBus osd{SharedPtr<SystemTrayIcon>()};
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

  OSDDBus osd{SharedPtr<SystemTrayIcon>()};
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

  OSDDBus osd{SharedPtr<SystemTrayIcon>()};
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

  OSDDBus osd{SharedPtr<SystemTrayIcon>()};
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

  OSDDBus osd{SharedPtr<SystemTrayIcon>()};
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
