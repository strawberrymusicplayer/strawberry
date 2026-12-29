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

#ifndef GSTTHREADTASKPOOL_H
#define GSTTHREADTASKPOOL_H

#include <gst/gst.h>

// Returns a task pool which runs each task in its own thread, which ends with the task.
// The thread is created by the thread which starts the task, so it has its priority, and it's not shared with other pipelines.
GstTaskPool *GstThreadTaskPool();

// Returns true when background pipelines need their own threads, since GLib before 2.75.3 creates the threads of its thread pools in the thread which starts the task.
// Then the streaming threads of a pipeline started from a thread with the idle priority get the idle priority, and they're reused for playback from the thread pool, an unprivileged thread can't leave the idle scheduling policy again.
bool GstBackgroundPipelinesNeedOwnThreads();

// Gives the tasks of a background pipeline, which is started from a thread with the idle priority, their own threads, when GstBackgroundPipelinesNeedOwnThreads() is true.
// The task pool can only be set when the task is created, so call it from the synchronous bus handler of the pipeline.
void GstSetBackgroundTaskPool(GstMessage *message);

// A synchronous bus handler which only calls GstSetBackgroundTaskPool(), for pipelines which have no synchronous bus handler of their own.
GstBusSyncReply GstBackgroundTaskPoolBusSyncHandler(GstBus *bus, GstMessage *message, gpointer user_data);

#endif  // GSTTHREADTASKPOOL_H
