/*
 * Strawberry Music Player
 * Copyright 2010, David Sansome <me@davidsansome.com>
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

#ifndef THREADUTILS_H
#define THREADUTILS_H

#include <QtGlobal>

namespace Utilities {

// Borrowed from schedutils
enum class IoPriority {
  IOPRIO_CLASS_NONE = 0,
  IOPRIO_CLASS_RT,
  IOPRIO_CLASS_BE,
  IOPRIO_CLASS_IDLE,
};

long SetThreadIOPriority(const IoPriority priority);

// Resets the I/O priority of the calling thread to the priority of the main thread, which keeps the priority the process was started with, like with ionice.
long ResetThreadIOPriority();

#ifdef Q_OS_LINUX
// Returns the I/O priority for ResetThreadIOPriority() to set, from the I/O priority of the main thread as ioprio_get() returns it.
// Kernels before 5.15 return the class none with level 4 for a thread which never had its priority set, which ioprio_set() rejects, so the class none is returned without a level.
long ThreadIOPriorityToReset(const long main_thread_io_priority);
#endif

}  // namespace Utilities

#endif  // THREADUTILS_H
