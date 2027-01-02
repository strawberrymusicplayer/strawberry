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

#include <algorithm>

#include "gtest_include.h"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QString>
#include <QUrl>
#include <QAction>
#include <QMenu>
#include <QSystemTrayIcon>
#include <QSignalSpy>
#include <QScreen>
#include <QSize>
#include <QList>
#include <QJsonObject>
#include <QJsonArray>
#include <QScopeGuard>
#include <QTest>

#ifdef HAVE_DBUS
#  include <QDBusConnection>
#  include <QDBusMessage>
#  include <QDBusVirtualObject>
#endif

#include "core/song.h"
#include "systemtrayicon/qtsystemtrayicon.h"

#include "offscreenscreens.h"
#ifdef HAVE_DBUS
#  include "privatesessionbus.h"
#endif

using namespace Qt::Literals::StringLiterals;

namespace {

// Regression test: the icon and tooltip were only set when the system tray was available when the icon was created, so the icon never appeared when the system tray became available later.
// The offscreen platform used by the tests has no system tray, like a desktop which starts the system tray after Strawberry.
TEST(SystemTrayIconTest, IconIsSetWhenSystemTrayIsNotAvailable) {

  if (QSystemTrayIcon::isSystemTrayAvailable()) {
    GTEST_SKIP() << "The system tray is available.";
  }

  QtSystemTrayIcon systemtrayicon;
  EXPECT_FALSE(systemtrayicon.IsSystemTrayAvailable());
  EXPECT_FALSE(systemtrayicon.icon().isNull());
  EXPECT_EQ(QCoreApplication::applicationName(), systemtrayicon.toolTip());

  Song song(Song::Source::LocalFile);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  systemtrayicon.SetNowPlaying(song, QUrl());
  EXPECT_EQ(song.PrettyTitleWithArtist(), systemtrayicon.toolTip());

  // Qt adds a visible icon to the system tray when it becomes available.
  systemtrayicon.setVisible(true);
  EXPECT_TRUE(systemtrayicon.isVisible());

}

// Regression test: the tray popup was sent unescaped, so with the StatusNotifierItem system tray, which Qt uses on other platforms than X11, the notification server read the song text as markup.
TEST(SystemTrayIconTest, PopupMessageIsEscapedForStatusNotifierItemSystemTray) {

#if !defined(Q_OS_UNIX) || defined(Q_OS_MACOS)
  GTEST_SKIP() << "The system tray shows the messages as plain text.";
#endif
  if (QGuiApplication::platformName() == "xcb"_L1) {
    GTEST_SKIP() << "On X11 the system tray depends on the desktop.";
  }

  EXPECT_EQ(u"Foo &lt;Bar&gt; &amp; Baz"_s, QtSystemTrayIcon::PopupMessage(u"Foo <Bar> & Baz"_s));

}

// Regression test: a double-click, which the system tray sends as a trigger for the click followed by a double-click, showed the window and hid it again.
TEST(SystemTrayIconTest, DoubleClickShowsOrHidesOnce) {

  QtSystemTrayIcon systemtrayicon;
  QSystemTrayIcon *qt_systemtrayicon = systemtrayicon.findChild<QSystemTrayIcon*>();
  ASSERT_TRUE(qt_systemtrayicon);
  QSignalSpy show_hide_spy(&systemtrayicon, &QtSystemTrayIcon::ShowHide);

  Q_EMIT qt_systemtrayicon->activated(QSystemTrayIcon::Trigger);
  EXPECT_EQ(1, show_hide_spy.count());

  Q_EMIT qt_systemtrayicon->activated(QSystemTrayIcon::Trigger);
  Q_EMIT qt_systemtrayicon->activated(QSystemTrayIcon::DoubleClick);
  EXPECT_EQ(2, show_hide_spy.count());

}

// Regression test: the icon was made and set again for each progress update, every 10 seconds while playing, also when the progress was not shown in the icon, or had not changed.
TEST(SystemTrayIconTest, IconIsOnlySetWhenShownProgressChanges) {

  QtSystemTrayIcon systemtrayicon;
  systemtrayicon.SetTrayiconProgress(false);

  qint64 icon_key = systemtrayicon.icon().cacheKey();
  systemtrayicon.SetProgress(50);
  EXPECT_EQ(icon_key, systemtrayicon.icon().cacheKey());

  // The progress is shown when it's enabled.
  systemtrayicon.SetTrayiconProgress(true);
  EXPECT_NE(icon_key, systemtrayicon.icon().cacheKey());

  icon_key = systemtrayicon.icon().cacheKey();
  systemtrayicon.SetProgress(50);
  EXPECT_EQ(icon_key, systemtrayicon.icon().cacheKey());

  systemtrayicon.SetProgress(60);
  EXPECT_NE(icon_key, systemtrayicon.icon().cacheKey());

}

// Regression test: stop was enabled in the menu of the tray icon until something was played, also when it was disabled in the main window.
TEST(SystemTrayIconTest, MenuActionsAreEnabledLikeActionsOfMainWindow) {

  QAction action_previous(u"Previous track"_s);
  QAction action_play(u"Play"_s);
  QAction action_stop(u"Stop"_s);
  QAction action_stop_after(u"Stop after this track"_s);
  QAction action_next(u"Next track"_s);
  QAction action_mute(u"Mute"_s);
  QAction action_love(u"Love"_s);
  QAction action_quit(u"Quit"_s);
  action_stop.setEnabled(false);
  action_love.setEnabled(false);

  QtSystemTrayIcon systemtrayicon;
  systemtrayicon.SetupMenu(&action_previous, &action_play, &action_stop, &action_stop_after, &action_next, &action_mute, &action_love, &action_quit);

  const auto menu_action_enabled = [&systemtrayicon](const QString &text) {
    const QList<QAction*> actions = systemtrayicon.contextMenu()->actions();
    for (const QAction *action : actions) {
      if (action->text() == text) return action->isEnabled();
    }
    ADD_FAILURE() << "No action " << text.toStdString();
    return false;
  };

  EXPECT_TRUE(menu_action_enabled(u"Previous track"_s));
  EXPECT_TRUE(menu_action_enabled(u"Play"_s));
  EXPECT_FALSE(menu_action_enabled(u"Stop"_s));
  EXPECT_TRUE(menu_action_enabled(u"Stop after this track"_s));
  EXPECT_TRUE(menu_action_enabled(u"Next track"_s));
  EXPECT_TRUE(menu_action_enabled(u"Mute"_s));
  EXPECT_FALSE(menu_action_enabled(u"Love"_s));
  EXPECT_TRUE(menu_action_enabled(u"Quit"_s));

  systemtrayicon.SetPlaying(true);
  EXPECT_TRUE(menu_action_enabled(u"Stop"_s));

  systemtrayicon.SetStopped();
  EXPECT_FALSE(menu_action_enabled(u"Stop"_s));

}

#ifdef HAVE_DBUS

// A system tray which counts the icons which are added to it.
class FakeStatusNotifierWatcher : public QDBusVirtualObject {
 public:
  explicit FakeStatusNotifierWatcher() : icons(0) {}

  QString introspect(const QString &path) const override {
    Q_UNUSED(path)
    return QString();
  }

  bool handleMessage(const QDBusMessage &message, const QDBusConnection &connection) override {
    if (message.member() != "RegisterStatusNotifierItem"_L1) return false;
    ++icons;
    connection.send(message.createReply());
    return true;
  }

  int icons;
};

// Regression test: on X11, the icon never appeared when the system tray was started after the icon was created, while the system tray was available, so the window could be hidden without an icon to show it again.
TEST(SystemTrayIconTest, IconIsAddedToSystemTrayStartedLaterOnX11) {

  if (QGuiApplication::platformName() != "xcb"_L1) {
    GTEST_SKIP() << "On other platforms than X11, the icon is added by Qt.";
  }

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  QAction action(u"Action"_s);
  QtSystemTrayIcon systemtrayicon;
  systemtrayicon.SetupMenu(&action, &action, &action, &action, &action, &action, &action, &action);
  Song song(Song::Source::LocalFile);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  systemtrayicon.SetNowPlaying(song, QUrl());
  systemtrayicon.SetPlaying(true);
  systemtrayicon.setVisible(true);
  const qint64 icon_key = systemtrayicon.icon().cacheKey();
  QtSystemTrayIcon hidden_systemtrayicon;

  QDBusConnection session_bus = QDBusConnection::sessionBus();
  ASSERT_TRUE(session_bus.isConnected());
  FakeStatusNotifierWatcher status_notifier_watcher;
  ASSERT_TRUE(session_bus.registerVirtualObject(u"/StatusNotifierWatcher"_s, &status_notifier_watcher));
  ASSERT_TRUE(session_bus.registerService(u"org.kde.StatusNotifierWatcher"_s));

  ASSERT_TRUE(QTest::qWaitFor([&status_notifier_watcher]() { return status_notifier_watcher.icons > 0; }));
  EXPECT_TRUE(systemtrayicon.isVisible());
  EXPECT_EQ(icon_key, systemtrayicon.icon().cacheKey());
  EXPECT_EQ(song.PrettyTitleWithArtist(), systemtrayicon.toolTip());
  ASSERT_TRUE(systemtrayicon.contextMenu());
  EXPECT_FALSE(systemtrayicon.contextMenu()->isEmpty());

  const QList<QSystemTrayIcon*> qt_systemtrayicons = systemtrayicon.findChildren<QSystemTrayIcon*>();
  ASSERT_EQ(1, qt_systemtrayicons.count());
  QSignalSpy show_hide_spy(&systemtrayicon, &QtSystemTrayIcon::ShowHide);
  Q_EMIT qt_systemtrayicons.at(0)->activated(QSystemTrayIcon::Trigger);
  EXPECT_EQ(1, show_hide_spy.count());

  // The hidden icon is not added until it's shown.
  QTest::qWait(200);
  EXPECT_FALSE(hidden_systemtrayicon.isVisible());
  EXPECT_EQ(1, status_notifier_watcher.icons);
  hidden_systemtrayicon.setVisible(true);
  EXPECT_TRUE(QTest::qWaitFor([&status_notifier_watcher]() { return status_notifier_watcher.icons == 2; }));

  // It's added once when the system tray is restarted.
  hidden_systemtrayicon.setVisible(false);
  ASSERT_TRUE(session_bus.unregisterService(u"org.kde.StatusNotifierWatcher"_s));
  QTest::qWait(200);
  ASSERT_TRUE(session_bus.registerService(u"org.kde.StatusNotifierWatcher"_s));
  EXPECT_TRUE(QTest::qWaitFor([&status_notifier_watcher]() { return status_notifier_watcher.icons == 3; }));
  QTest::qWait(200);
  EXPECT_EQ(3, status_notifier_watcher.icons);

  session_bus.unregisterService(u"org.kde.StatusNotifierWatcher"_s);
  session_bus.unregisterObject(u"/StatusNotifierWatcher"_s);

}

#endif  // HAVE_DBUS

#ifdef HAVE_QPA_QPLATFORMNATIVEINTERFACE

// Returns the highest device pixel ratio of the screens.
qreal MaxDevicePixelRatio() {

  qreal device_pixel_ratio = 1.0;
  const QList<QScreen*> screens = QGuiApplication::screens();
  for (const QScreen *screen : screens) {
    device_pixel_ratio = std::max(device_pixel_ratio, screen->devicePixelRatio());
  }

  return device_pixel_ratio;

}

// Returns the size in device pixels of the icon.
QSize IconSize(const QtSystemTrayIcon &systemtrayicon) {

  return systemtrayicon.icon().availableSizes().value(0);

}

// Regression test: the icon was drawn for the device pixel ratio of the main window when it was created, and was not drawn again when a screen with a higher device pixel ratio was added, or the scale of a screen changed.
TEST(SystemTrayIconTest, IconIsDrawnForDevicePixelRatioOfScreens) {

  if (QGuiApplication::platformName() != "offscreen"_L1) GTEST_SKIP() << "Needs the offscreen platform to add screens.";

  const QJsonObject original_configuration = OffscreenConfiguration();
  const QScopeGuard restore_configuration([original_configuration]() { SetOffscreenConfiguration(original_configuration); });

  QtSystemTrayIcon systemtrayicon;
  // Shows the progress, so the icon is drawn.
  systemtrayicon.SetTrayiconProgress(true);
  const qreal first_device_pixel_ratio = MaxDevicePixelRatio();
  const QSize first_icon_size = IconSize(systemtrayicon);
  ASSERT_FALSE(first_icon_size.isEmpty());

  QJsonObject two_screens = original_configuration;
  two_screens[u"screens"_s] = QJsonArray { OffscreenScreen(u"First"_s, 0), OffscreenScreen(u"Second"_s, 800, 2) };
  SetOffscreenConfiguration(two_screens);
  ASSERT_EQ(2, QGuiApplication::screens().count());
  ASSERT_EQ(first_device_pixel_ratio * 2, MaxDevicePixelRatio());
  // The icon has more device pixels, it's not scaled up beyond the largest size of the icon, so it's not necessarily twice the size.
  EXPECT_TRUE(QTest::qWaitFor([&systemtrayicon, first_icon_size]() { return IconSize(systemtrayicon).width() > first_icon_size.width(); }));

  // It's drawn for the lower device pixel ratio again when the screen is removed.
  SetOffscreenConfiguration(original_configuration);
  EXPECT_TRUE(QTest::qWaitFor([&systemtrayicon, first_icon_size]() { return IconSize(systemtrayicon) == first_icon_size; }));

}

#endif  // HAVE_QPA_QPLATFORMNATIVEINTERFACE

}  // namespace
