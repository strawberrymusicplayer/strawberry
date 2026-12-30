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

inline QJsonObject OffscreenConfiguration() {

  QPlatformNativeInterface *native_interface = QGuiApplication::platformNativeInterface();
  using GetConfiguration = QJsonObject (*)(QPlatformNativeInterface*);
  GetConfiguration get_configuration = reinterpret_cast<GetConfiguration>(native_interface->nativeResourceForIntegration("configuration"));
  return get_configuration(native_interface);

}

inline void SetOffscreenConfiguration(const QJsonObject &configuration) {

  QPlatformNativeInterface *native_interface = QGuiApplication::platformNativeInterface();
  using SetConfiguration = void (*)(const QJsonObject&, QPlatformNativeInterface*);
  SetConfiguration set_configuration = reinterpret_cast<SetConfiguration>(native_interface->nativeResourceForIntegration("setConfiguration"));
  set_configuration(configuration, native_interface);
  QCoreApplication::processEvents();

}

inline bool OffscreenMovesWindowsBetweenScreens() {

  return QLibraryInfo::version() >= QVersionNumber(6, 11, 2);

}

inline QJsonObject OffscreenScreen(const QString &name, const int x, const int scale_factor = 1) {

  return QJsonObject { { QStringLiteral("name"), name }, { QStringLiteral("x"), x }, { QStringLiteral("y"), 0 }, { QStringLiteral("width"), 800 }, { QStringLiteral("height"), 800 }, { QStringLiteral("logicalDpi"), 96 * scale_factor }, { QStringLiteral("logicalBaseDpi"), 96 }, { QStringLiteral("dpr"), 1.0 } };

}

#endif  // HAVE_QPA_QPLATFORMNATIVEINTERFACE

#endif  // OFFSCREENSCREENS_H
