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

#ifndef FILEMANAGERUTILS_H
#define FILEMANAGERUTILS_H

#include <QList>
#include <QUrl>

class QWidget;

namespace Utilities {

// Opens the directories of the files in the file browser, the parent is the window for the dialogs asking about many directories.
void OpenInFileBrowser(const QList<QUrl> &urls, QWidget *parent = nullptr);

}  // namespace Utilities

#endif  // FILEMANAGERUTILS_H
