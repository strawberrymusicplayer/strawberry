/*
 * Strawberry Music Player
 * Copyright 2024-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef FILEFILTERCONSTANTS_H
#define FILEFILTERCONSTANTS_H

#include <QtGlobal>

constexpr char kAllFilesFilterSpec[] = QT_TRANSLATE_NOOP("FileFilter", "All Files (*)");

constexpr char kAudioFileFilter[] =
    "*.wav *.wave *.flac *.wv *.wavpack *.ogg *.oga *.opus *.spx *.speex *.ape *.mpc *.mp+ *.mpp "
    "*.mp2 *.mp3 *.m4a *.mp4 *.aac *.asf *.wma "
    "*.aif *.aiff *.aifc *.mka *.tta *.dsf *.dsd *.dff *.webm "
    "*.ac3 *.dts "
    "*.mod *.module *.nst *.wow *.s3m *.xm *.it "
    "*.spc *.vgm "
    "*.tak";

constexpr char kPlaylistFileFilter[] = "*.cue *.m3u *.m3u8 *.pls *.xspf *.asx *.asxini";

constexpr char kLoadImageFileFilter[] = QT_TRANSLATE_NOOP("FileFilter", "Images (*.png *.jpg *.jpeg *.bmp *.gif *.xpm *.pbm *.pgm *.ppm *.xbm *.webp)");
constexpr char kSaveImageFileFilter[] = QT_TRANSLATE_NOOP("FileFilter", "Images (*.png *.jpg *.jpeg *.bmp *.xpm *.pbm *.ppm *.xbm *.webp)");

#endif  // FILEFILTERCONSTANTS_H
