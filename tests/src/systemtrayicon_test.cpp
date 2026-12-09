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

#include <QCoreApplication>
#include <QGuiApplication>
#include <QString>
#include <QUrl>
#include <QSystemTrayIcon>
#include <QSignalSpy>

#include "core/song.h"
#include "systemtrayicon/qtsystemtrayicon.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// Regression test: the icon and tooltip were only set when the system tray was available when the icon was created, so the icon never appeared when the system tray became available later.
// The offscreen platform used by the tests has no system tray, like a desktop which starts the system tray after Strawberry.
TEST(SystemTrayIconTest, IconIsSetWhenSystemTrayIsNotAvailable) {

  if (QSystemTrayIcon::isSystemTrayAvailable()) {
    GTEST_SKIP() << "The system tray is available.";
  }

  SystemTrayIcon systemtrayicon;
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

  EXPECT_EQ(u"Foo &lt;Bar&gt; &amp; Baz"_s, SystemTrayIcon::PopupMessage(u"Foo <Bar> & Baz"_s));

}

// Regression test: a double-click, which the system tray sends as a trigger for the click followed by a double-click, showed the window and hid it again.
TEST(SystemTrayIconTest, DoubleClickShowsOrHidesOnce) {

  SystemTrayIcon systemtrayicon;
  QSignalSpy show_hide_spy(&systemtrayicon, &SystemTrayIcon::ShowHide);

  Q_EMIT systemtrayicon.activated(QSystemTrayIcon::Trigger);
  EXPECT_EQ(1, show_hide_spy.count());

  Q_EMIT systemtrayicon.activated(QSystemTrayIcon::Trigger);
  Q_EMIT systemtrayicon.activated(QSystemTrayIcon::DoubleClick);
  EXPECT_EQ(2, show_hide_spy.count());

}

// Regression test: the icon was made and set again for each progress update, every 10 seconds while playing, also when the progress was not shown in the icon, or had not changed.
TEST(SystemTrayIconTest, IconIsOnlySetWhenShownProgressChanges) {

  SystemTrayIcon systemtrayicon;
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

}  // namespace
