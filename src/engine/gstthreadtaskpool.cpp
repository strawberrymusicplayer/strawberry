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

#include <glib.h>
#include <glib-object.h>
#include <gst/gst.h>

#include <QtGlobal>

#include "gstthreadtaskpool.h"

namespace {

struct GstStrawberryThreadTaskPool {
  GstTaskPool parent;
};

struct GstStrawberryThreadTaskPoolClass {
  GstTaskPoolClass parent_class;
};

struct ThreadTask {
  GstTaskPoolFunction function;
  gpointer user_data;
};

gpointer RunThreadTask(gpointer data) {

  ThreadTask *thread_task = static_cast<ThreadTask*>(data);
  thread_task->function(thread_task->user_data);
  delete thread_task;

  return nullptr;

}

// The default task pool prepares a GLib thread pool, the threads are created for each task instead.
void ThreadTaskPoolPrepare(GstTaskPool *pool, GError **error) {

  Q_UNUSED(pool)
  Q_UNUSED(error)

}

void ThreadTaskPoolCleanup(GstTaskPool *pool) {

  Q_UNUSED(pool)

}

// No handle is returned, like the default task pool, so the task is joined by GstTask, which waits until the task function returned, and the thread is not joined, it ends after that.
// Otherwise a task which is started again without being joined would replace the handle, and its thread would not be released.
gpointer ThreadTaskPoolPush(GstTaskPool *pool, GstTaskPoolFunction function, gpointer user_data, GError **error) {

  Q_UNUSED(pool)

  ThreadTask *thread_task = new ThreadTask { function, user_data };
  GThread *thread = g_thread_try_new("strawberry-task", RunThreadTask, thread_task, error);
  if (thread) {
    g_thread_unref(thread);
  }
  else {
    delete thread_task;
  }

  return nullptr;

}

void ThreadTaskPoolJoin(GstTaskPool *pool, gpointer id) {

  Q_UNUSED(pool)
  Q_UNUSED(id)

}

#ifdef __GNUC__
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wold-style-cast"
#endif
G_DEFINE_TYPE(GstStrawberryThreadTaskPool, gst_strawberry_thread_task_pool, GST_TYPE_TASK_POOL)
#ifdef __GNUC__
#  pragma GCC diagnostic pop
#endif

void gst_strawberry_thread_task_pool_class_init(GstStrawberryThreadTaskPoolClass *klass) {

  GstTaskPoolClass *task_pool_class = GST_TASK_POOL_CLASS(klass);
  task_pool_class->prepare = ThreadTaskPoolPrepare;
  task_pool_class->cleanup = ThreadTaskPoolCleanup;
  task_pool_class->push = ThreadTaskPoolPush;
  task_pool_class->join = ThreadTaskPoolJoin;

}

void gst_strawberry_thread_task_pool_init(GstStrawberryThreadTaskPool *pool) {

  Q_UNUSED(pool)

}

}  // namespace

// Returns a task pool which runs each task in its own thread, which ends with the task.
// The thread is created by the thread which starts the task, so it has its priority, and it's not shared with other pipelines.
GstTaskPool *GstThreadTaskPool() {

  // The task pool has no state, so one is used for all pipelines, and kept until the process ends, like the default task pool of GStreamer.
  static GstTaskPool *pool = []() {
    GstTaskPool *thread_task_pool = static_cast<GstTaskPool*>(g_object_new(gst_strawberry_thread_task_pool_get_type(), nullptr));
    gst_object_ref_sink(thread_task_pool);
    gst_task_pool_prepare(thread_task_pool, nullptr);
    return thread_task_pool;
  }();

  return pool;

}

// Returns true when background pipelines need their own threads, since GLib before 2.75.3 creates the threads of its thread pools in the thread which starts the task.
// Then the streaming threads of a pipeline started from a thread with the idle priority get the idle priority, and they're reused for playback from the thread pool, an unprivileged thread can't leave the idle scheduling policy again.
bool GstBackgroundPipelinesNeedOwnThreads() {

  static const bool need_own_threads = glib_check_version(2, 75, 3) != nullptr;
  return need_own_threads;

}

// Gives the tasks of a background pipeline, which is started from a thread with the idle priority, their own threads, when GstBackgroundPipelinesNeedOwnThreads() is true.
// The task pool can only be set when the task is created, so call it from the synchronous bus handler of the pipeline.
void GstSetBackgroundTaskPool(GstMessage *message) {

  if (GST_MESSAGE_TYPE(message) != GST_MESSAGE_STREAM_STATUS || !GstBackgroundPipelinesNeedOwnThreads()) return;

  GstStreamStatusType type = GST_STREAM_STATUS_TYPE_CREATE;
  GstElement *owner = nullptr;
  gst_message_parse_stream_status(message, &type, &owner);
  if (type != GST_STREAM_STATUS_TYPE_CREATE) return;

  const GValue *value = gst_message_get_stream_status_object(message);
  if (!value || !G_VALUE_HOLDS(value, GST_TYPE_TASK)) return;

  GstTask *task = GST_TASK(g_value_get_object(value));
  if (task) {
    gst_task_set_pool(task, GstThreadTaskPool());
  }

}

// A synchronous bus handler which only calls GstSetBackgroundTaskPool(), for pipelines which have no synchronous bus handler of their own.
GstBusSyncReply GstBackgroundTaskPoolBusSyncHandler(GstBus *bus, GstMessage *message, gpointer user_data) {

  Q_UNUSED(bus)
  Q_UNUSED(user_data)

  GstSetBackgroundTaskPool(message);

  return GST_BUS_PASS;

}
