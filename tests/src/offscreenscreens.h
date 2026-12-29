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

#ifndef OFFSCREENSCREENS_H
#define OFFSCREENSCREENS_H

#include "config.h"

#ifdef HAVE_QPA_QPLATFORMNATIVEINTERFACE

#  include <QCoreApplication>
#  include <QGuiApplication>
#  include <QString>
#  include <QJsonObject>
#  include <QLibraryInfo>
#  include <QVersionNumber>

#  include <qpa/qplatformnativeinterface.h>

// Helpers for tests which add and remove screens of the offscreen platform, the test needs to link Qt::GuiPrivate.

// Returns the screen configuration of the offscreen platform.
inline QJsonObject OffscreenConfiguration() {

  QPlatformNativeInterface *native_interface = QGuiApplication::platformNativeInterface();
  using GetConfiguration = QJsonObject (*)(QPlatformNativeInterface*);
  GetConfiguration get_configuration = reinterpret_cast<GetConfiguration>(native_interface->nativeResourceForIntegration("configuration"));
  return get_configuration(native_interface);

}

// Sets the screen configuration of the offscreen platform, screens are added and removed by their name.
inline void SetOffscreenConfiguration(const QJsonObject &configuration) {

  QPlatformNativeInterface *native_interface = QGuiApplication::platformNativeInterface();
  using SetConfiguration = void (*)(const QJsonObject&, QPlatformNativeInterface*);
  SetConfiguration set_configuration = reinterpret_cast<SetConfiguration>(native_interface->nativeResourceForIntegration("setConfiguration"));
  set_configuration(configuration, native_interface);
  // The screens are added and removed with window system events.
  QCoreApplication::processEvents();

}

// Returns whether a window moved to another screen of the offscreen platform is moved to that screen with the geometry of that screen.
// Before Qt 6.11.2 and Qt 6.12.0, the offscreen platform did not send a screen change when a window was moved to another screen, see QTBUG-145444.
inline bool OffscreenMovesWindowsBetweenScreens() {

  return QLibraryInfo::version() >= QVersionNumber(6, 11, 2);

}

// The offscreen windows don't use the device pixel ratio of the screen, the scale factor is applied by Qt from the logical DPI of the screen instead.
inline QJsonObject OffscreenScreen(const QString &name, const int x, const int scale_factor = 1) {

  return QJsonObject { { QStringLiteral("name"), name }, { QStringLiteral("x"), x }, { QStringLiteral("y"), 0 }, { QStringLiteral("width"), 800 }, { QStringLiteral("height"), 800 }, { QStringLiteral("logicalDpi"), 96 * scale_factor }, { QStringLiteral("logicalBaseDpi"), 96 }, { QStringLiteral("dpr"), 1.0 } };

}

#endif  // HAVE_QPA_QPLATFORMNATIVEINTERFACE

#endif  // OFFSCREENSCREENS_H
