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

#ifndef GSTSTALL_TEST_UTILS_H
#define GSTSTALL_TEST_UTILS_H

#include <atomic>

#include <glib.h>
#include <glib-object.h>
#include <gst/gst.h>

#include <QtGlobal>

class WavParserStaller {
 public:
  explicit WavParserStaller(const bool drop_eos = true) : drop_eos_(drop_eos), signal_id_(g_signal_lookup("element-added", GST_TYPE_BIN)), hook_id_(g_signal_add_emission_hook(signal_id_, 0, ElementAdded, this, nullptr)) {}
  ~WavParserStaller() { g_signal_remove_emission_hook(signal_id_, hook_id_); }

  int stalled() const { return stalled_.load(); }

 private:
  Q_DISABLE_COPY(WavParserStaller)

  static GstPadProbeReturn DropUntilFlushed(GstPad *pad, GstPadProbeInfo *info, gpointer data) {

    Q_UNUSED(pad)

    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) return GST_PAD_PROBE_DROP;

    switch (GST_EVENT_TYPE(GST_PAD_PROBE_INFO_EVENT(info))) {
      case GST_EVENT_FLUSH_STOP:
        return GST_PAD_PROBE_REMOVE;
      case GST_EVENT_EOS:
        return *static_cast<const bool*>(data) ? GST_PAD_PROBE_DROP : GST_PAD_PROBE_OK;
      default:
        return GST_PAD_PROBE_OK;
    }

  }

  static gboolean ElementAdded(GSignalInvocationHint *hint, const guint n_param_values, const GValue *param_values, gpointer data) {

    Q_UNUSED(hint)
    Q_UNUSED(n_param_values)

    WavParserStaller *staller = static_cast<WavParserStaller*>(data);
    if (staller->stalled_ > 0) return TRUE;

    GstElement *element = GST_ELEMENT(g_value_get_object(&param_values[1]));
    GstElementFactory *factory = gst_element_get_factory(element);
    if (factory && qstrcmp(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)), "wavparse") == 0) {
      if (GstPad *pad = gst_element_get_static_pad(element, "src")) {
        gst_pad_add_probe(pad, static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM | GST_PAD_PROBE_TYPE_EVENT_FLUSH), DropUntilFlushed, &staller->drop_eos_, nullptr);
        gst_object_unref(pad);
        ++staller->stalled_;
      }
    }

    return TRUE;

  }

  bool drop_eos_;
  std::atomic<int> stalled_ = 0;
  const guint signal_id_;
  const gulong hook_id_;
};

#endif  // GSTSTALL_TEST_UTILS_H
