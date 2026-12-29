/*
 * Strawberry Music Player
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

#ifndef GSTSTARTUP_H
#define GSTSTARTUP_H

#include <QString>

namespace GstStartup {

// Sets the environment for GStreamer, GIO and libsoup, call it before QApplication is constructed, while no other threads are running, since they can read the environment while it's changed.
void SetEnvironment();
void SetHTTPEnvironment();

// Initializes GStreamer, call SetEnvironment() first.
bool Initialize(QString &error);

// Initializes GStreamer and writes the fingerprint of the file to the standard output, for the --create-fingerprint commandline option, call SetEnvironment() first.
bool CreateFingerprint(const QString &filename);

}  // namespace GstStartup

#endif  // GSTSTARTUP_H
