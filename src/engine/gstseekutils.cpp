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

#include <glib.h>
#include <glib-object.h>
#include <gst/gst.h>

#include <QtGlobal>

#include "gstseekutils.h"

namespace {

gint CompareParserReadsFile(gconstpointer item, gconstpointer data) {

  Q_UNUSED(data)

  GstPad *pad = gst_element_get_static_pad(GST_ELEMENT(g_value_get_object(static_cast<const GValue*>(item))), "sink");
  if (!pad) return 1;

  const bool reads_file = GST_PAD_MODE(pad) == GST_PAD_MODE_PULL;
  gst_object_unref(pad);

  return reads_file ? 0 : 1;

}

}  // namespace

// MP3 and AAC frames don't have a time, so without the accurate flag the parser estimates the position from the bitrate, and plays from the wrong position, but reports the requested position.
// With the flag the parser reads the file up to the position, which takes longer, so it's not used for other formats, which find the position without it.
// It's only used when the parser reads the file itself, not for MP3 or AAC in a container, or a stream from the network.
GstSeekFlags GstSeekFlagsForPipeline(GstElement *pipeline) {

  for (const char *factory_name : { "mpegaudioparse", "aacparse" }) {
    GstIterator *iterator = gst_bin_iterate_all_by_element_factory_name(GST_BIN(pipeline), factory_name);
    if (!iterator) continue;
    GValue value = G_VALUE_INIT;
    const bool found = gst_iterator_find_custom(iterator, CompareParserReadsFile, &value, nullptr);
    gst_iterator_free(iterator);
    if (found) {
      g_value_unset(&value);
      return static_cast<GstSeekFlags>(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE);
    }
  }

  return GST_SEEK_FLAG_FLUSH;

}
