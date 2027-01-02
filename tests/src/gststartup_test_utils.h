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

#ifndef GSTSTARTUP_TEST_UTILS_H
#define GSTSTARTUP_TEST_UTILS_H

#include <gst/gst.h>

#include "gtest_include.h"

#include <QString>

#include "engine/gststartup.h"

inline void InitializeGStreamer() {

  QString error;
  ASSERT_TRUE(GstStartup::Initialize(error)) << error.toStdString();

}

inline bool HasGStreamerDecoder(const char *caps_description) {

  GstCaps *caps = gst_caps_from_string(caps_description);
  if (!caps) return false;
  GList *decoders = gst_element_factory_list_get_elements(GST_ELEMENT_FACTORY_TYPE_DECODER, GST_RANK_MARGINAL);
  GList *matching_decoders = gst_element_factory_list_filter(decoders, caps, GST_PAD_SINK, FALSE);
  const bool found = matching_decoders != nullptr;
  gst_plugin_feature_list_free(matching_decoders);
  gst_plugin_feature_list_free(decoders);
  gst_caps_unref(caps);

  return found;

}

#endif  // GSTSTARTUP_TEST_UTILS_H
