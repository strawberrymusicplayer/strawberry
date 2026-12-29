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

#ifndef GSTIOPRIORITY_H
#define GSTIOPRIORITY_H

#include <glib.h>
#include <gst/gst.h>

#include <QtGlobal>

#include "utilities/threadutils.h"

// Sets the I/O priority of the streaming threads of a pipeline, which read the files.
// The streaming threads are from a thread pool which all pipelines share, so the priority is set when a thread enters a task of the pipeline, and reset to the priority Strawberry was started with when it leaves, otherwise a thread could keep the priority when it's reused for playback.
// The stream status messages are posted from the streaming thread itself, so call it from the synchronous bus handler, also while the pipeline is stopped, so the priority is reset.
inline void GstSetStreamingThreadIOPriority(GstMessage *message, const Utilities::IoPriority io_priority) {

  if (GST_MESSAGE_TYPE(message) != GST_MESSAGE_STREAM_STATUS) return;

  GstStreamStatusType type = GST_STREAM_STATUS_TYPE_CREATE;
  GstElement *owner = nullptr;
  gst_message_parse_stream_status(message, &type, &owner);
  switch (type) {
    case GST_STREAM_STATUS_TYPE_ENTER:
      Utilities::SetThreadIOPriority(io_priority);
      break;
    case GST_STREAM_STATUS_TYPE_LEAVE:
      Utilities::ResetThreadIOPriority();
      break;
    default:
      break;
  }

}

// A synchronous bus handler which only sets the I/O priority of the streaming threads, for when the pipeline is stopped, the priority is passed in the user data with GINT_TO_POINTER().
inline GstBusSyncReply GstStreamingThreadIOPriorityBusSyncHandler(GstBus *bus, GstMessage *message, gpointer io_priority) {

  Q_UNUSED(bus)

  GstSetStreamingThreadIOPriority(message, static_cast<Utilities::IoPriority>(GPOINTER_TO_INT(io_priority)));

  return GST_BUS_PASS;

}

#endif  // GSTIOPRIORITY_H
