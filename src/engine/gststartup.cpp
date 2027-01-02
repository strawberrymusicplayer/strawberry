/*
 * Strawberry Music Player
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

#include "config.h"

#include <cstring>
#include <iostream>
#include <glib.h>

#include <gst/gst.h>
#include <gst/pbutils/pbutils.h>

#include <QtGlobal>
#include <QCoreApplication>
#include <QString>
#include <QDir>
#include <QFile>

#include "core/logging.h"
#include "core/standardpaths.h"
#include "settings/settings.h"
#include "constants/backendsettings.h"
#include "utilities/envutils.h"

#ifdef HAVE_GSTFASTSPECTRUM
#  include "gstfastspectrumplugin.h"
#endif

#ifdef HAVE_CHROMAPRINT
#  include "chromaprinter.h"
#endif

#include "gststartup.h"

using namespace Qt::Literals::StringLiterals;

namespace GstStartup {

// Initializes GStreamer, call SetEnvironment() first.
bool Initialize(QString &error) {

  // gst_init() exits the application when GStreamer can't be initialized, without a message the user can see.
  GError *gerror = nullptr;
  if (!gst_init_check(nullptr, nullptr, &gerror)) {
    error = gerror ? QString::fromUtf8(gerror->message) : u"Unknown error"_s;
    if (gerror) g_error_free(gerror);
    return false;
  }
  gst_pb_utils_init();

  // GLib thread pools take the scheduling settings of the thread which creates the first of them, and GStreamer creates its thread pool for the streaming threads with the first task.
  // A task is created here on the main thread, otherwise the pool could be created on the moodbar or waveform thread, which run with the idle priority, and the streaming threads for playback would get it too.
  // With GLib before 2.75.3, the threads are created by the thread which starts the task, and only the scheduling settings of the main thread are set on them, which an unprivileged thread with the idle priority can't do, so the background pipelines get their own threads instead, see GstSetBackgroundTaskPool().
  GstTask *task = gst_task_new([](gpointer user_data) { Q_UNUSED(user_data) }, nullptr, nullptr);
  gst_object_unref(task);

#ifdef HAVE_GSTFASTSPECTRUM
  gst_strawberry_fastspectrum_register_static();
#endif

#ifdef Q_OS_WIN32
  // Use directsoundsink as the default sink on Windows.
  // wasapisink does not support device switching and wasapi2sink has issues, see #1227.
  GstRegistry *reg = gst_registry_get();
  if (reg) {
    if (GstPluginFeature *directsoundsink = gst_registry_lookup_feature(reg, "directsoundsink")) {
      gst_plugin_feature_set_rank(directsoundsink, GST_RANK_PRIMARY);
      gst_object_unref(directsoundsink);
    }
    if (GstPluginFeature *wasapisink = gst_registry_lookup_feature(reg, "wasapisink")) {
      gst_plugin_feature_set_rank(wasapisink, GST_RANK_SECONDARY);
      gst_object_unref(wasapisink);
    }
    if (GstPluginFeature *wasapi2sink = gst_registry_lookup_feature(reg, "wasapi2sink")) {
      gst_plugin_feature_set_rank(wasapi2sink, GST_RANK_SECONDARY);
      gst_object_unref(wasapi2sink);
    }
  }
#endif

  return true;

}

// Sets the environment for GStreamer, GIO and libsoup, call it before QApplication is constructed, while no other threads are running, since they can read the environment while it's changed.
void SetEnvironment() {

#ifdef USE_BUNDLE

  const QString app_path = QCoreApplication::applicationDirPath();

  // Set plugin root path
  QString plugin_root_path;
#  if defined(Q_OS_MACOS)
  plugin_root_path = QDir::cleanPath(app_path + "/../PlugIns"_L1);
#  elif defined(Q_OS_UNIX)
  plugin_root_path = QDir::cleanPath(app_path + "/../plugins"_L1);
#  elif defined(Q_OS_WIN32)
  plugin_root_path = app_path;
#  endif

  // Set GIO module path
  const QStringList gio_module_paths = QStringList() << plugin_root_path + u"/gio/modules"_s << plugin_root_path + u"/gio-modules"_s;

  // Set GStreamer plugin scanner path
  QString gst_plugin_scanner;
#  if defined(Q_OS_UNIX)
  gst_plugin_scanner = plugin_root_path + "/gst-plugin-scanner"_L1;
#  endif

  // Set GStreamer plugin path
  QString gst_plugin_path;
#  if defined(Q_OS_WIN32)
  gst_plugin_path = plugin_root_path + "/gstreamer-plugins"_L1;
#  else
  gst_plugin_path = plugin_root_path + "/gstreamer"_L1;
#  endif

  bool gio_module_path_found = false;
  for (const QString &gio_module_path : gio_module_paths) {
    if (QDir(gio_module_path).exists()) {
      qLog(Debug) << "Setting GIO module path to" << gio_module_path;
      Utilities::SetEnv("GIO_EXTRA_MODULES", gio_module_path);
      gio_module_path_found = true;
      break;
    }
  }
  if (!gio_module_path_found) {
    qLog(Error) << "GIO module path not found";
  }

  if (!gst_plugin_scanner.isEmpty()) {
    if (QFile::exists(gst_plugin_scanner)) {
      qLog(Debug) << "Setting GStreamer plugin scanner to" << gst_plugin_scanner;
      Utilities::SetEnv("GST_PLUGIN_SCANNER", gst_plugin_scanner);
    }
    else {
      qLog(Error) << "GStreamer plugin scanner" << gst_plugin_scanner << "does not exist.";
    }
  }

  if (!gst_plugin_path.isEmpty()) {
    if (QDir(gst_plugin_path).exists()) {
      qLog(Debug) << "Setting GStreamer plugin path to" << gst_plugin_path;
      Utilities::SetEnv("GST_PLUGIN_PATH", gst_plugin_path);
      // Never load plugins from anywhere else.
      Utilities::SetEnv("GST_PLUGIN_SYSTEM_PATH", gst_plugin_path);
    }
    else {
      qLog(Error) << "GStreamer plugin path" << gst_plugin_path << "does not exist.";
    }
  }

#endif  // USE_BUNDLE

#if defined(Q_OS_WIN32) || defined(Q_OS_MACOS)
  QString gst_registry_filename = StandardPaths::WritableLocation(StandardPaths::StandardLocation::AppLocalDataLocation) + QStringLiteral("/gst-registry-%1-bin").arg(QCoreApplication::applicationVersion());
  qLog(Debug) << "Setting GStreamer registry file to" << gst_registry_filename;
  Utilities::SetEnv("GST_REGISTRY", gst_registry_filename);
#endif

  SetHTTPEnvironment();

}

void SetHTTPEnvironment() {

  // libsoup, which GStreamer uses for HTTP streams, only checks whether SOUP_FORCE_HTTP1 is set, and only the first time it connects, so it's set once at startup, from SetEnvironment().
  // Changing the setting needs a restart, when HTTP/2 is enabled the variable is not removed, so it can still be set in the environment Strawberry is started with.
  Settings s;
  s.beginGroup(BackendSettings::kSettingsGroup);
  const bool http2_enabled = s.value(BackendSettings::kHTTP2, BackendSettings::kDefaultHTTP2).toBool();
  s.endGroup();

  if (!http2_enabled) {
    Utilities::SetEnv("SOUP_FORCE_HTTP1", u"1"_s);
  }

  qLog(Debug) << "SOUP_FORCE_HTTP1:" << (qEnvironmentVariableIsSet("SOUP_FORCE_HTTP1") ? "ON" : "OFF");

}

// Initializes GStreamer and writes the fingerprint of the file to the standard output, for the --create-fingerprint commandline option, call SetEnvironment() first.
bool CreateFingerprint(const QString &filename) {

#ifdef HAVE_CHROMAPRINT
  QString error;
  if (!Initialize(error)) {
    qLog(Error) << "Could not initialize GStreamer:" << error;
    return false;
  }
  Chromaprinter chromaprinter(filename);
  const QString fingerprint = chromaprinter.CreateFingerprint();
  if (fingerprint.isEmpty()) return false;
  std::cout << fingerprint.toLocal8Bit().constData() << std::endl;
  return true;
#else
  Q_UNUSED(filename)
  qLog(Error) << "Strawberry was built without Chromaprint, fingerprints can't be created.";
  return false;
#endif

}

}  // namespace GstStartup
