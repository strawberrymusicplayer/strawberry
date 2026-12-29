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

#include <QtGlobal>
#include <QThread>

#ifdef Q_OS_LINUX
#  include <sched.h>
#  include <unistd.h>
#  include <sys/syscall.h>
#endif

#include <glib.h>
#include <gst/gst.h>

#include "gststartup_test_utils.h"

namespace {

#ifdef Q_OS_LINUX

struct StreamingThreadPriority {
  int policy = -1;
  long io_priority = -1;
};

// Runs a short pipeline, and returns the scheduling policy and I/O priority of its streaming thread, read in the thread itself.
StreamingThreadPriority RunPipeline() {

  StreamingThreadPriority priority;

  const GstBusSyncHandler sync_handler = [](GstBus *bus, GstMessage *message, gpointer data) {
    Q_UNUSED(bus)
    if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_STREAM_STATUS) {
      GstStreamStatusType type = GST_STREAM_STATUS_TYPE_CREATE;
      GstElement *owner = nullptr;
      gst_message_parse_stream_status(message, &type, &owner);
      if (type == GST_STREAM_STATUS_TYPE_ENTER) {
        StreamingThreadPriority *streaming_thread_priority = static_cast<StreamingThreadPriority*>(data);
        streaming_thread_priority->policy = sched_getscheduler(0);
        streaming_thread_priority->io_priority = syscall(SYS_ioprio_get, 1, 0);
      }
    }
    return GST_BUS_PASS;
  };

  GstElement *pipeline = gst_parse_launch("audiotestsrc num-buffers=5 ! fakesink", nullptr);
  if (!pipeline) return priority;
  GstBus *bus = gst_element_get_bus(pipeline);
  gst_bus_set_sync_handler(bus, sync_handler, &priority, nullptr);
  gst_element_set_state(pipeline, GST_STATE_PLAYING);
  GstMessage *message = gst_bus_timed_pop_filtered(bus, 10 * GST_SECOND, static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
  if (message) gst_message_unref(message);
  gst_element_set_state(pipeline, GST_STATE_NULL);
  gst_bus_set_sync_handler(bus, nullptr, nullptr, nullptr);
  gst_object_unref(bus);
  gst_object_unref(pipeline);

  return priority;

}

// Regression test: the GStreamer thread pool was created with the first task, when that was on the moodbar or waveform thread, which run with the idle priority, all streaming threads got the idle scheduling policy and I/O priority, also for playback.
// This test must be the only one in its binary, since the thread pool is created once in each process.
TEST(GstStartupTest, StreamingThreadsDontGetTheIdlePriorityOfTheFirstPipeline) {

  // GLib before 2.75.3 creates the threads in the thread which starts the task, then they have its priority.
  if (glib_check_version(2, 75, 3) != nullptr) {
    GTEST_SKIP() << "GLib before 2.75.3 creates the threads of a thread pool in the thread which starts the task.";
  }

  InitializeGStreamer();

  // Like the moodbar and waveform loaders, the first pipeline is started from a thread with the idle priority, which also sets the idle I/O priority.
  StreamingThreadPriority idle_thread_priority;
  StreamingThreadPriority first_priority;
  QThread *thread = QThread::create([&idle_thread_priority, &first_priority]() {
    syscall(SYS_ioprio_set, 1, 0, 3 << 13);
    idle_thread_priority.policy = sched_getscheduler(0);
    idle_thread_priority.io_priority = syscall(SYS_ioprio_get, 1, 0);
    first_priority = RunPipeline();
  });
  thread->start(QThread::IdlePriority);
  ASSERT_TRUE(thread->wait(30000));
  delete thread;

  ASSERT_EQ(SCHED_IDLE, idle_thread_priority.policy);
  ASSERT_EQ(3, idle_thread_priority.io_priority >> 13);

  // The streaming threads of the first pipeline, and of playback after it on another thread, don't have the idle priority.
  EXPECT_NE(SCHED_IDLE, first_priority.policy);
  EXPECT_NE(3, first_priority.io_priority >> 13);
  const StreamingThreadPriority playback_priority = RunPipeline();
  EXPECT_NE(SCHED_IDLE, playback_priority.policy);
  EXPECT_NE(3, playback_priority.io_priority >> 13);

}

#endif  // Q_OS_LINUX

}  // namespace
