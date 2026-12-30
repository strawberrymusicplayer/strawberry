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

#include <cerrno>
#include <mutex>

#include <QtGlobal>
#include <QString>

#ifdef Q_OS_LINUX
#  include <unistd.h>
#  include <sys/syscall.h>
#endif

#ifdef Q_OS_MACOS
#  include <sys/resource.h>
#endif

#include "core/logging.h"
#include "threadutils.h"

namespace Utilities {

#ifdef Q_OS_LINUX
namespace {

// From the ioprio_set system call, the priority is the class shifted by 13 bits, with the level within the class in the lower bits.
constexpr int kIoPrioWhoProcess = 1;
constexpr int kIoPrioClassShift = 13;
// The level within the class, from 0 (highest) to 7 (lowest), 4 is the default, the idle class has no levels, and the class none, which resets the priority, is rejected with a level.
constexpr int kIoPrioLevel = 4;

long GetThreadId() {
  return syscall(SYS_gettid);
}

void LogIOPriorityReadFailure(const int error) {

  static std::once_flag io_priority_read_failure_logged;
  std::call_once(io_priority_read_failure_logged, [error]() { qLog(Warning) << "Failed to read the I/O priority of the main thread:" << qt_error_string(error); });

}

}  // namespace
#endif  // Q_OS_LINUX

#if defined(Q_OS_LINUX) || defined(Q_OS_MACOS)
namespace {

// The I/O priority is set each time a streaming thread enters or leaves a task, so when it can't be set, like in a sandbox which blocks it, it's only logged once.
void LogIOPriorityFailure(const int error) {

  static std::once_flag io_priority_failure_logged;
  std::call_once(io_priority_failure_logged, [error]() { qLog(Warning) << "Failed to set the I/O priority of a thread:" << qt_error_string(error); });

}

}  // namespace
#endif

long SetThreadIOPriority(const IoPriority priority) {

#ifdef Q_OS_LINUX
  const int level = priority == IoPriority::IOPRIO_CLASS_NONE ? 0 : kIoPrioLevel;
  const long result = syscall(SYS_ioprio_set, kIoPrioWhoProcess, GetThreadId(), level | static_cast<int>(priority) << kIoPrioClassShift);
  if (result != 0) LogIOPriorityFailure(errno);
  return result;
#elif defined(Q_OS_MACOS)
  const int result = setpriority(PRIO_DARWIN_THREAD, 0, priority == IoPriority::IOPRIO_CLASS_IDLE ? PRIO_DARWIN_BG : 0);
  if (result != 0) LogIOPriorityFailure(errno);
  return result;
#else
  Q_UNUSED(priority);
  return 0;
#endif

}

// Resets the I/O priority of the calling thread to the priority of the main thread, which keeps the priority the process was started with, like with ionice.
long ResetThreadIOPriority() {

#ifdef Q_OS_LINUX
  // The thread ID of the main thread is the process ID, Strawberry doesn't set the priority of the main thread, so it has the priority the process was started with.
  // It's read each time, so a priority set with ionice for the running process is used too.
  const long main_thread_io_priority = syscall(SYS_ioprio_get, kIoPrioWhoProcess, getpid());
  if (main_thread_io_priority < 0) {
    LogIOPriorityReadFailure(errno);
    return SetThreadIOPriority(IoPriority::IOPRIO_CLASS_NONE);
  }
  const long result = syscall(SYS_ioprio_set, kIoPrioWhoProcess, GetThreadId(), ThreadIOPriorityToReset(main_thread_io_priority));
  if (result != 0) LogIOPriorityFailure(errno);
  return result;
#elif defined(Q_OS_MACOS)
  // The background priority of the process is separate from the background priority of the thread, so resetting the thread keeps the priority of the process.
  return SetThreadIOPriority(IoPriority::IOPRIO_CLASS_NONE);
#else
  return 0;
#endif

}

#ifdef Q_OS_LINUX
// Returns the I/O priority for ResetThreadIOPriority() to set, from the I/O priority of the main thread as ioprio_get() returns it.
// Kernels before 5.15 return the class none with level 4 for a thread which never had its priority set, which ioprio_set() rejects, so the class none is returned without a level.
long ThreadIOPriorityToReset(const long main_thread_io_priority) {

  if (main_thread_io_priority >> kIoPrioClassShift == static_cast<long>(IoPriority::IOPRIO_CLASS_NONE)) return 0;

  return main_thread_io_priority;

}
#endif

}  // namespace Utilities
