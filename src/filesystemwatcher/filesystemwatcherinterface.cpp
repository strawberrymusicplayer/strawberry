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

#include "filesystemwatcherinterface.h"

FileSystemWatcherInterface::FileSystemWatcherInterface(QObject *parent)
    : QObject(parent) {}

// Watches the paths again, also when they're watched already, since the directory at a path can have been moved away and replaced, then the watch is still for the directory which was moved.
// Removes the watches and adds them again, unless the file system watcher does this itself when a path is added again.
void FileSystemWatcherInterface::RenewPaths(const QStringList &paths) {

  RemovePaths(paths);
  AddPaths(paths);

}
