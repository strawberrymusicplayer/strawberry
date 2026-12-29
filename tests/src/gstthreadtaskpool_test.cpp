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
#include <QFileInfo>
#include <QElapsedTimer>
#include <QString>

#ifdef Q_OS_LINUX
#  include <sched.h>
#  include <unistd.h>
#  include <sys/syscall.h>
#endif

#include <glib.h>
#include <gst/gst.h>

#include "gststartup_test_utils.h"
#include "engine/gstthreadtaskpool.h"

namespace {

#ifdef Q_OS_LINUX

enum class TaskPool {
  Default,
  ThreadTaskPool,
};

struct StreamingThread {
  long thread_id = -1;
  int policy = -1;
  long io_priority = -1;
};

struct PipelineRun {
  TaskPool task_pool = TaskPool::Default;
  bool eos = false;
  StreamingThread streaming_thread;
};

// Runs a short pipeline, and returns whether it reached the end of the stream, and the thread ID, scheduling policy and I/O priority of its streaming thread, read in the thread itself.
PipelineRun RunPipeline(const TaskPool task_pool) {

  PipelineRun run;
  run.task_pool = task_pool;

  const GstBusSyncHandler sync_handler = [](GstBus *bus, GstMessage *message, gpointer data) {
    Q_UNUSED(bus)
    PipelineRun *pipeline_run = static_cast<PipelineRun*>(data);
    if (GST_MESSAGE_TYPE(message) != GST_MESSAGE_STREAM_STATUS) return GST_BUS_PASS;
    GstStreamStatusType type = GST_STREAM_STATUS_TYPE_CREATE;
    GstElement *owner = nullptr;
    gst_message_parse_stream_status(message, &type, &owner);
    // The task pool is set with all GLib versions, so it's tested also when Strawberry only uses it with older GLib.
    if (type == GST_STREAM_STATUS_TYPE_CREATE && pipeline_run->task_pool == TaskPool::ThreadTaskPool) {
      const GValue *value = gst_message_get_stream_status_object(message);
      if (value && G_VALUE_HOLDS(value, GST_TYPE_TASK)) {
        gst_task_set_pool(GST_TASK(g_value_get_object(value)), GstThreadTaskPool());
      }
    }
    if (type == GST_STREAM_STATUS_TYPE_ENTER) {
      pipeline_run->streaming_thread.thread_id = syscall(SYS_gettid);
      pipeline_run->streaming_thread.policy = sched_getscheduler(0);
      pipeline_run->streaming_thread.io_priority = syscall(SYS_ioprio_get, 1, 0);
    }
    return GST_BUS_PASS;
  };

  GstElement *pipeline = gst_parse_launch("audiotestsrc num-buffers=5 ! fakesink", nullptr);
  if (!pipeline) return run;
  GstBus *bus = gst_element_get_bus(pipeline);
  gst_bus_set_sync_handler(bus, sync_handler, &run, nullptr);
  gst_element_set_state(pipeline, GST_STATE_PLAYING);
  GstMessage *message = gst_bus_timed_pop_filtered(bus, 10 * GST_SECOND, static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
  if (message) {
    run.eos = GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS;
    gst_message_unref(message);
  }
  gst_element_set_state(pipeline, GST_STATE_NULL);
  gst_bus_set_sync_handler(bus, nullptr, nullptr, nullptr);
  gst_object_unref(bus);
  gst_object_unref(pipeline);

  return run;

}

// Returns true when the thread of the process has ended, within the timeout.
bool ThreadEnded(const long thread_id) {

  const QString path = QStringLiteral("/proc/self/task/%1").arg(thread_id);
  QElapsedTimer timer;
  timer.start();
  while (QFileInfo::exists(path)) {
    if (timer.elapsed() > 5000) return false;
    QThread::msleep(10);
  }

  return true;

}

// Regression test: with GLib before 2.75.3, the streaming threads of a pipeline started from a thread with the idle priority got the idle priority, and they were reused for playback from the thread pool.
// The background pipelines get their own threads, which have the priority of the thread starting the pipeline, and end with the task, so they're not reused for playback.
// This test must be the only one in its binary, since the GLib thread pool is created once in each process.
TEST(GstThreadTaskPoolTest, BackgroundPipelineThreadsAreNotReusedForPlayback) {

  InitializeGStreamer();

  EXPECT_EQ(glib_check_version(2, 75, 3) != nullptr, GstBackgroundPipelinesNeedOwnThreads());

  // Like the moodbar and waveform loaders, the background pipeline is started from a thread with the idle priority, which also sets the idle I/O priority.
  PipelineRun background_run;
  QThread *thread = QThread::create([&background_run]() {
    syscall(SYS_ioprio_set, 1, 0, 3 << 13);
    background_run = RunPipeline(TaskPool::ThreadTaskPool);
  });
  thread->start(QThread::IdlePriority);
  ASSERT_TRUE(thread->wait(30000));
  delete thread;

  // The streaming thread of the background pipeline has the priority of the thread which started it, and it ends with the pipeline.
  EXPECT_TRUE(background_run.eos);
  ASSERT_GT(background_run.streaming_thread.thread_id, 0);
  EXPECT_EQ(SCHED_IDLE, background_run.streaming_thread.policy);
  EXPECT_EQ(3, background_run.streaming_thread.io_priority >> 13);
  EXPECT_TRUE(ThreadEnded(background_run.streaming_thread.thread_id));

  // The streaming thread for playback, from the GLib thread pool, doesn't have the idle priority.
  const PipelineRun playback_run = RunPipeline(TaskPool::Default);
  EXPECT_TRUE(playback_run.eos);
  EXPECT_NE(background_run.streaming_thread.thread_id, playback_run.streaming_thread.thread_id);
  EXPECT_NE(SCHED_IDLE, playback_run.streaming_thread.policy);
  EXPECT_NE(3, playback_run.streaming_thread.io_priority >> 13);

}

#endif  // Q_OS_LINUX

}  // namespace
