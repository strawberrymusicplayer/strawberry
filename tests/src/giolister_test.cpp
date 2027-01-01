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

#include <atomic>
#include <functional>
#include <memory>

#include <glib.h>
#include <glib-object.h>
#include <gio/gio.h>

#include <QtGlobal>
#include <QCoreApplication>
#include <QDir>
#include <QList>
#include <QMutex>
#include <QMutexLocker>
#include <QObject>
#include <QSemaphore>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QUrl>
#include <QVariantList>

#include "device/giolister.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// The functions of the volume monitor, volume and mount which were called, and the ones called outside of the main thread.
QMutex mutex_calls;
QStringList calls;
QStringList calls_in_other_thread;

void AddCall(const QString &function) {

  QMutexLocker l(&mutex_calls);
  calls << function;
  if (QThread::currentThread() != QCoreApplication::instance()->thread()) {
    calls_in_other_thread << function;
  }

}

bool WasCalled(const QString &function) {

  QMutexLocker l(&mutex_calls);
  return calls.contains(function);

}

QStringList CallsInOtherThread() {

  QMutexLocker l(&mutex_calls);
  return calls_in_other_thread;

}

bool WaitFor(const std::function<bool()> &condition) {
  return QTest::qWaitFor(condition, 10000);
}

GVolume *test_volume = nullptr;
GMount *test_mount = nullptr;
GVolumeMonitor *test_monitor = nullptr;
bool test_volume_exists = true;
bool test_volume_mounted = false;
bool test_mount_can_unmount = true;
bool test_volume_can_eject = false;
bool test_mount_is_slow = false;
GTask *test_pending_mount = nullptr;
const char *test_mount_error = nullptr;
GIOErrorEnum test_mount_error_code = G_IO_ERROR_FAILED;
const char *test_unmount_error = nullptr;
GIOErrorEnum test_unmount_error_code = G_IO_ERROR_FAILED;
std::atomic<bool> test_block_filesystem_info = false;
std::atomic<quint64> test_filesystem_free = 500;
QSemaphore filesystem_info_started;
QSemaphore filesystem_info_continue;
GType test_volume_type = G_TYPE_INVALID;
GType test_mount_type = G_TYPE_INVALID;
GType test_file_type = G_TYPE_INVALID;

char *CopyData(gpointer object, const char *key) {
  return g_strdup(static_cast<const char*>(g_object_get_data(G_OBJECT(object), key)));
}

GType RegisterType(const GType parent_type, const char *name, const GClassInitFunc class_init, const GType interface_type, const GInterfaceInitFunc interface_init) {

  GTypeQuery query;
  g_type_query(parent_type, &query);
  const GType type = g_type_register_static_simple(parent_type, name, static_cast<guint>(query.class_size), class_init, static_cast<guint>(query.instance_size), nullptr, static_cast<GTypeFlags>(0));
  if (interface_init) {
    const GInterfaceInfo interface_info = {interface_init, nullptr, nullptr};
    g_type_add_interface_static(type, interface_type, &interface_info);
  }

  return type;

}

gboolean FinishTask(GTask *task, const QString &function, const GIOErrorEnum error_code = G_IO_ERROR_FAILED, const char *error = nullptr) {

  AddCall(function);
  if (error) {
    g_task_return_new_error(task, G_IO_ERROR, error_code, "%s", error);
  }
  else {
    g_task_return_boolean(task, TRUE);
  }
  g_object_unref(task);

  return TRUE;

}

void InitVolumeInterface(gpointer iface, gpointer data) {

  Q_UNUSED(data)

  GVolumeIface *volume_iface = static_cast<GVolumeIface*>(iface);
  volume_iface->get_name = [](GVolume *volume) -> char* { Q_UNUSED(volume) AddCall(u"volume_get_name"_s); return g_strdup("Test volume"); };
  volume_iface->get_uuid = [](GVolume *volume) -> char* { AddCall(u"volume_get_uuid"_s); return CopyData(volume, G_VOLUME_IDENTIFIER_KIND_UUID); };
  volume_iface->get_identifier = [](GVolume *volume, const char *kind) -> char* { AddCall(u"volume_get_identifier"_s); return CopyData(volume, kind); };
  volume_iface->get_activation_root = [](GVolume *volume) -> GFile* {
    const char *uri = static_cast<const char*>(g_object_get_data(G_OBJECT(volume), "uri"));
    return uri ? g_file_new_for_uri(uri) : nullptr;
  };
  volume_iface->get_drive = [](GVolume *volume) -> GDrive* { Q_UNUSED(volume) AddCall(u"volume_get_drive"_s); return nullptr; };
  volume_iface->get_mount = [](GVolume *volume) -> GMount* {
    AddCall(u"volume_get_mount"_s);
    return volume == test_volume && test_volume_mounted ? static_cast<GMount*>(g_object_ref(test_mount)) : nullptr;
  };
  volume_iface->can_eject = [](GVolume *volume) -> gboolean { Q_UNUSED(volume) AddCall(u"volume_can_eject"_s); return test_volume_can_eject; };
  volume_iface->eject_with_operation = [](GVolume *volume, GMountUnmountFlags flags, GMountOperation *operation, GCancellable *cancellable, GAsyncReadyCallback callback, gpointer callback_data) {
    Q_UNUSED(flags)
    Q_UNUSED(operation)
    FinishTask(g_task_new(volume, cancellable, callback, callback_data), u"volume_eject"_s, test_unmount_error_code, test_unmount_error);
  };
  volume_iface->eject_with_operation_finish = [](GVolume *volume, GAsyncResult *result, GError **error) -> gboolean {
    Q_UNUSED(volume)
    AddCall(u"volume_eject_finish"_s);
    return g_task_propagate_boolean(G_TASK(result), error);
  };
  volume_iface->mount_fn = [](GVolume *volume, GMountMountFlags flags, GMountOperation *operation, GCancellable *cancellable, GAsyncReadyCallback callback, gpointer callback_data) {
    Q_UNUSED(flags)
    Q_UNUSED(operation)
    GTask *task = g_task_new(volume, cancellable, callback, callback_data);
    // Like GVfs, mounting a volume which is already being mounted fails.
    if (test_pending_mount) {
      FinishTask(task, u"volume_mount"_s, G_IO_ERROR_FAILED, "A mount operation is already pending");
    }
    else if (test_mount_is_slow) {
      AddCall(u"volume_mount"_s);
      test_pending_mount = task;
    }
    else {
      FinishTask(task, u"volume_mount"_s, test_mount_error_code, test_mount_error);
    }
  };
  volume_iface->mount_finish = [](GVolume *volume, GAsyncResult *result, GError **error) -> gboolean {
    Q_UNUSED(volume)
    AddCall(u"volume_mount_finish"_s);
    return g_task_propagate_boolean(G_TASK(result), error);
  };

}

void InitMountInterface(gpointer iface, gpointer data) {

  Q_UNUSED(data)

  GMountIface *mount_iface = static_cast<GMountIface*>(iface);
  // The URI isn't supported, so no file system is found for it, and it's not an internal mount of the system.
  mount_iface->get_root = [](GMount *mount) -> GFile* {
    AddCall(u"mount_get_root"_s);
    if (g_object_get_data(G_OBJECT(mount), "has-filesystem")) {
      GFile *file = static_cast<GFile*>(g_object_new(test_file_type, nullptr));
      g_object_set_data_full(G_OBJECT(file), "type", CopyData(mount, "type"), g_free);
      g_object_set_data_full(G_OBJECT(file), "path", CopyData(mount, "path"), g_free);
      return file;
    }
    const char *path = static_cast<const char*>(g_object_get_data(G_OBJECT(mount), "path"));
    return path ? g_file_new_for_path(path) : g_file_new_for_uri("strawberrytest://device/");
  };
  mount_iface->get_name = [](GMount *mount) -> char* { Q_UNUSED(mount) AddCall(u"mount_get_name"_s); return g_strdup("Test mount"); };
  mount_iface->get_icon = [](GMount *mount) -> GIcon* { Q_UNUSED(mount) AddCall(u"mount_get_icon"_s); return g_themed_icon_new("drive-removable-media"); };
  mount_iface->get_uuid = [](GMount *mount) -> char* { Q_UNUSED(mount) AddCall(u"mount_get_uuid"_s); return nullptr; };
  mount_iface->get_volume = [](GMount *mount) -> GVolume* { AddCall(u"mount_get_volume"_s); gpointer volume = g_object_get_data(G_OBJECT(mount), "volume"); return volume ? static_cast<GVolume*>(g_object_ref(volume)) : nullptr; };
  mount_iface->get_drive = [](GMount *mount) -> GDrive* { Q_UNUSED(mount) AddCall(u"mount_get_drive"_s); return nullptr; };
  mount_iface->can_eject = [](GMount *mount) -> gboolean { Q_UNUSED(mount) AddCall(u"mount_can_eject"_s); return FALSE; };
  mount_iface->can_unmount = [](GMount *mount) -> gboolean { Q_UNUSED(mount) AddCall(u"mount_can_unmount"_s); return test_mount_can_unmount; };
  mount_iface->unmount_with_operation = [](GMount *mount, GMountUnmountFlags flags, GMountOperation *operation, GCancellable *cancellable, GAsyncReadyCallback callback, gpointer callback_data) {
    Q_UNUSED(flags)
    Q_UNUSED(operation)
    FinishTask(g_task_new(mount, cancellable, callback, callback_data), u"mount_unmount"_s, test_unmount_error_code, test_unmount_error);
  };
  mount_iface->unmount_with_operation_finish = [](GMount *mount, GAsyncResult *result, GError **error) -> gboolean {
    Q_UNUSED(mount)
    AddCall(u"mount_unmount_finish"_s);
    return g_task_propagate_boolean(G_TASK(result), error);
  };

}

// A root of a mount with a file system which can only be read when it has a type.
void InitFileInterface(gpointer iface, gpointer data) {

  Q_UNUSED(data)

  GFileIface *file_iface = static_cast<GFileIface*>(iface);
  // The path is only set in the main thread, where the mount is read, since the file system is read in the thread of the lister, and the temporary directory is in an internal mount of the system.
  file_iface->get_path = [](GFile *file) -> char* { return QThread::currentThread() == QCoreApplication::instance()->thread() ? CopyData(file, "path") : nullptr; };
  file_iface->get_uri = [](GFile *file) -> char* {
    const char *path = static_cast<const char*>(g_object_get_data(G_OBJECT(file), "path"));
    return path ? g_filename_to_uri(path, nullptr, nullptr) : g_strdup("strawberrytest://device/");
  };
  file_iface->find_enclosing_mount = [](GFile *file, GCancellable *cancellable, GError **error) -> GMount* {
    Q_UNUSED(file)
    Q_UNUSED(cancellable)
    Q_UNUSED(error)
    return static_cast<GMount*>(g_object_ref(test_mount));
  };
  file_iface->query_filesystem_info = [](GFile *file, const char *attributes, GCancellable *cancellable, GError **error) -> GFileInfo* {
    Q_UNUSED(attributes)
    Q_UNUSED(cancellable)
    const char *type = static_cast<const char*>(g_object_get_data(G_OBJECT(file), "type"));
    if (!type) {
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "The file system could not be read");
      return nullptr;
    }
    if (test_block_filesystem_info) {
      filesystem_info_started.release();
      filesystem_info_continue.tryAcquire(1, 3000);
    }
    GFileInfo *info = g_file_info_new();
    g_file_info_set_attribute_uint64(info, G_FILE_ATTRIBUTE_FILESYSTEM_SIZE, 1000);
    g_file_info_set_attribute_uint64(info, G_FILE_ATTRIBUTE_FILESYSTEM_FREE, test_filesystem_free);
    g_file_info_set_attribute_string(info, G_FILE_ATTRIBUTE_FILESYSTEM_TYPE, type);
    return info;
  };

}

void InitMonitorClass(gpointer monitor_class, gpointer data) {

  Q_UNUSED(data)

  GVolumeMonitorClass *volume_monitor_class = static_cast<GVolumeMonitorClass*>(monitor_class);
  volume_monitor_class->is_supported = []() -> gboolean { return TRUE; };
  volume_monitor_class->get_connected_drives = [](GVolumeMonitor *monitor) -> GList* { Q_UNUSED(monitor) return nullptr; };
  volume_monitor_class->get_volumes = [](GVolumeMonitor *monitor) -> GList* {
    test_monitor = monitor;
    AddCall(u"monitor_get_volumes"_s);
    return test_volume_exists ? g_list_append(nullptr, g_object_ref(test_volume)) : nullptr;
  };
  volume_monitor_class->get_mounts = [](GVolumeMonitor *monitor) -> GList* { Q_UNUSED(monitor) AddCall(u"monitor_get_mounts"_s); return nullptr; };
  volume_monitor_class->get_volume_for_uuid = [](GVolumeMonitor *monitor, const char *uuid) -> GVolume* { Q_UNUSED(monitor) Q_UNUSED(uuid) return nullptr; };
  volume_monitor_class->get_mount_for_uuid = [](GVolumeMonitor *monitor, const char *uuid) -> GMount* { Q_UNUSED(monitor) Q_UNUSED(uuid) return nullptr; };

}

GVolume *CreateVolume(const char *key = nullptr, const char *value = nullptr) {

  GVolume *volume = static_cast<GVolume*>(g_object_new(test_volume_type, nullptr));
  if (key) g_object_set_data_full(G_OBJECT(volume), key, g_strdup(value), g_free);

  return volume;

}

GMount *CreateMount(GVolume *volume, const char *path = nullptr) {

  GMount *mount = static_cast<GMount*>(g_object_new(test_mount_type, nullptr));
  g_object_set_data_full(G_OBJECT(mount), "volume", g_object_ref(volume), g_object_unref);
  g_object_set_data_full(G_OBJECT(mount), "path", g_strdup(path), g_free);

  return mount;

}

QString UnmountedId(GVolume *volume) {
  return QStringLiteral("Gio/unmounted/%1").arg(reinterpret_cast<qulonglong>(volume));
}

class GioListerTest : public ::testing::Test {
 protected:
  static void SetUpTestSuite() {

    test_volume_type = RegisterType(G_TYPE_OBJECT, "TestVolume", nullptr, G_TYPE_VOLUME, InitVolumeInterface);
    test_mount_type = RegisterType(G_TYPE_OBJECT, "TestMount", nullptr, G_TYPE_MOUNT, InitMountInterface);
    test_file_type = RegisterType(G_TYPE_OBJECT, "TestFile", nullptr, G_TYPE_FILE, InitFileInterface);
    test_volume = CreateVolume(G_VOLUME_IDENTIFIER_KIND_UUID, "test-uuid");
    test_mount = CreateMount(test_volume);

    // The extension points are registered with the default file system.
    g_vfs_get_default();
    GIOExtensionPoint *extension_point = g_io_extension_point_register(G_VOLUME_MONITOR_EXTENSION_POINT_NAME);
    g_io_extension_point_set_required_type(extension_point, G_TYPE_VOLUME_MONITOR);
    ASSERT_TRUE(g_io_extension_point_implement(G_VOLUME_MONITOR_EXTENSION_POINT_NAME, RegisterType(G_TYPE_VOLUME_MONITOR, "TestVolumeMonitor", InitMonitorClass, G_TYPE_INVALID, nullptr), "strawberrytest", 0));

  }

  void SetUp() override {

    test_volume_exists = true;
    test_volume_mounted = false;
    test_volume_can_eject = false;
    test_mount_can_unmount = true;
    test_mount_is_slow = false;
    test_mount_error = nullptr;
    test_unmount_error = nullptr;
    QMutexLocker l(&mutex_calls);
    calls.clear();
    calls_in_other_thread.clear();

  }
};

// Regression test: the volume monitor was created in the thread of the lister, so GVfs updated the mounts in that thread while they were read in the main thread, which crashed.
TEST_F(GioListerTest, VolumesAndMountsAreOnlyUsedInMainThread) {

  const QString unmounted_id = UnmountedId(test_volume);
  const QString mounted_id = u"Gio///test-uuid"_s;

  // The other volumes of the system are listed too.
  GioLister lister;
  QStringList added;
  QStringList changed;
  QStringList removed;
  QObject context;
  QObject::connect(&lister, &GioLister::DeviceAdded, &context, [&added](const QString &id) { added << id; });
  QObject::connect(&lister, &GioLister::DeviceChanged, &context, [&changed](const QString &id) { changed << id; });
  QObject::connect(&lister, &GioLister::DeviceRemoved, &context, [&removed](const QString &id) { removed << id; });

  // The volume is already connected, but not mounted.
  lister.Start();
  ASSERT_TRUE(WaitFor([&added, &unmounted_id]() { return added.contains(unmounted_id); }));
  EXPECT_TRUE(WasCalled(u"monitor_get_mounts"_s));
  EXPECT_TRUE(lister.DeviceNeedsMount(unmounted_id));
  EXPECT_EQ(u"Test volume"_s, lister.DeviceModel(unmounted_id));

  lister.MountDeviceAsync(unmounted_id);
  EXPECT_TRUE(WaitFor([]() { return WasCalled(u"volume_mount_finish"_s); }));

  test_volume_mounted = true;
  g_signal_emit_by_name(test_monitor, "mount-added", test_mount);
  ASSERT_TRUE(WaitFor([&added, &mounted_id]() { return added.contains(mounted_id); }));
  EXPECT_TRUE(removed.contains(unmounted_id));
  EXPECT_FALSE(lister.DeviceNeedsMount(mounted_id));

  g_signal_emit_by_name(test_monitor, "mount-changed", test_mount);
  lister.UpdateDeviceFreeSpace(mounted_id);
  EXPECT_TRUE(WaitFor([&changed, &mounted_id]() { return changed.contains(mounted_id); }));

  lister.UnmountDeviceAsync(mounted_id);
  EXPECT_TRUE(WaitFor([]() { return WasCalled(u"mount_unmount_finish"_s); }));

  added.clear();
  test_volume_mounted = false;
  g_signal_emit_by_name(test_monitor, "mount-removed", test_mount);
  EXPECT_TRUE(WaitFor([&removed, &mounted_id]() { return removed.contains(mounted_id); }));
  EXPECT_FALSE(lister.DeviceUniqueIDs().contains(mounted_id));
  EXPECT_TRUE(WaitFor([&added, &unmounted_id]() { return added.contains(unmounted_id); }));

  lister.StopThread();

  EXPECT_EQ(QStringList(), CallsInOtherThread());

}

// Regression test: a device which was unmounted while running wasn't listed any more, so it could not be mounted again.
TEST_F(GioListerTest, UnmountedVolumeIsListedAgain) {

  const QString unmounted_id = UnmountedId(test_volume);
  const QString mounted_id = u"Gio///test-uuid"_s;
  test_volume_mounted = true;

  GioLister lister;
  QStringList events;
  const auto add_event = [&events, &unmounted_id, &mounted_id](const QString &event, const QString &id) {
    if (id == unmounted_id) events << event + u" unmounted"_s;
    if (id == mounted_id) events << event + u" mounted"_s;
  };
  QObject context;
  QObject::connect(&lister, &GioLister::DeviceAdded, &context, [&add_event](const QString &id) { add_event(u"added"_s, id); });
  QObject::connect(&lister, &GioLister::DeviceRemoved, &context, [&add_event](const QString &id) { add_event(u"removed"_s, id); });
  lister.Start();
  ASSERT_TRUE(WaitFor([&events]() { return events == QStringList() << u"added mounted"_s; }));

  events.clear();
  test_volume_mounted = false;
  g_signal_emit_by_name(test_monitor, "mount-removed", test_mount);
  EXPECT_TRUE(WaitFor([&events]() { return events.count() == 2; }));
  EXPECT_EQ(QStringList() << u"removed mounted"_s << u"added unmounted"_s, events);
  EXPECT_TRUE(lister.DeviceNeedsMount(unmounted_id));

  events.clear();
  test_volume_mounted = true;
  g_signal_emit_by_name(test_monitor, "mount-added", test_mount);
  EXPECT_TRUE(WaitFor([&events]() { return events.count() == 2; }));
  EXPECT_EQ(QStringList() << u"removed unmounted"_s << u"added mounted"_s, events);

  // The device is unplugged or ejected.
  events.clear();
  test_volume_mounted = false;
  test_volume_exists = false;
  g_signal_emit_by_name(test_monitor, "mount-removed", test_mount);
  g_signal_emit_by_name(test_monitor, "volume-removed", test_volume);
  EXPECT_TRUE(WaitFor([&events]() { return !events.isEmpty(); }));
  QTest::qWait(200);
  EXPECT_EQ(QStringList() << u"removed mounted"_s, events);

  // It's also removed when the volume is removed after it was listed again.
  test_volume_exists = true;
  test_volume_mounted = true;
  g_signal_emit_by_name(test_monitor, "mount-added", test_mount);
  ASSERT_TRUE(WaitFor([&events]() { return events.count() == 2; }));
  events.clear();
  test_volume_mounted = false;
  g_signal_emit_by_name(test_monitor, "mount-removed", test_mount);
  ASSERT_TRUE(WaitFor([&events]() { return events.count() == 2; }));
  test_volume_exists = false;
  g_signal_emit_by_name(test_monitor, "volume-removed", test_volume);
  EXPECT_TRUE(WaitFor([&events]() { return events.count() == 3; }));
  EXPECT_EQ(QStringList() << u"removed mounted"_s << u"added unmounted"_s << u"removed unmounted"_s, events);

  lister.StopThread();

  EXPECT_EQ(QStringList(), CallsInOtherThread());

}

// Regression test: the error was only logged when a device could not be mounted, like an encrypted volume.
TEST_F(GioListerTest, FailedMountIsReported) {

  const QString unmounted_id = UnmountedId(test_volume);

  GioLister lister;
  QStringList added;
  QStringList errors;
  QObject context;
  QObject::connect(&lister, &GioLister::DeviceAdded, &context, [&added](const QString &id) { added << id; });
  QObject::connect(&lister, &GioLister::DeviceMountFailed, &context, [&errors](const QString &id, const QString &error) { errors << id + u'|' + error; });
  lister.Start();
  ASSERT_TRUE(WaitFor([&added, &unmounted_id]() { return added.contains(unmounted_id); }));

  test_mount_error = "A passphrase is required";
  test_mount_error_code = G_IO_ERROR_FAILED;
  lister.MountDeviceAsync(unmounted_id);
  EXPECT_TRUE(WaitFor([&errors]() { return !errors.isEmpty(); }));
  EXPECT_EQ(QStringList() << unmounted_id + u"|A passphrase is required"_s, errors);

  // Neither a successful mount, nor a device which is already mounted, is an error.
  const QList<const char*> unreported_errors = QList<const char*>() << nullptr << "Already mounted";
  test_mount_error_code = G_IO_ERROR_ALREADY_MOUNTED;
  for (const char *unreported_error : unreported_errors) {
    errors.clear();
    {
      QMutexLocker l(&mutex_calls);
      calls.clear();
    }
    test_mount_error = unreported_error;
    lister.MountDeviceAsync(unmounted_id);
    EXPECT_TRUE(WaitFor([]() { return WasCalled(u"volume_mount_finish"_s); }));
    QCoreApplication::processEvents();
    EXPECT_EQ(QStringList(), errors);
  }

  lister.StopThread();

}

// Regression test: an error was shown when a device was double-clicked again while it was being mounted.
TEST_F(GioListerTest, DeviceIsOnlyMountedOnceAtATime) {

  const QString unmounted_id = UnmountedId(test_volume);
  const auto mount_calls = []() {
    QMutexLocker l(&mutex_calls);
    return calls.count(u"volume_mount"_s);
  };

  GioLister lister;
  QStringList added;
  QStringList errors;
  int mount_requests = 0;
  QObject context;
  QObject::connect(&lister, &GioLister::DeviceAdded, &context, [&added](const QString &id) { added << id; });
  QObject::connect(&lister, &GioLister::DeviceMountFailed, &context, [&errors](const QString &id, const QString &error) { errors << id + u'|' + error; });
  QObject::connect(&lister, &GioLister::DeviceMounted, &context, [&mount_requests]() { ++mount_requests; });
  lister.Start();
  ASSERT_TRUE(WaitFor([&added, &unmounted_id]() { return added.contains(unmounted_id); }));

  test_mount_is_slow = true;
  lister.MountDeviceAsync(unmounted_id);
  ASSERT_TRUE(WaitFor([]() { return test_pending_mount != nullptr; }));
  lister.MountDeviceAsync(unmounted_id);
  EXPECT_TRUE(WaitFor([&mount_requests]() { return mount_requests == 2; }));
  for (int i = 0; i < 10; ++i) QCoreApplication::processEvents();
  EXPECT_EQ(1, mount_calls());
  EXPECT_EQ(QStringList(), errors);

  // It can be mounted again when the first mount failed, and the error of that is shown.
  g_task_return_new_error(test_pending_mount, G_IO_ERROR, G_IO_ERROR_FAILED, "Wrong passphrase");
  g_object_unref(test_pending_mount);
  test_pending_mount = nullptr;
  test_mount_is_slow = false;
  EXPECT_TRUE(WaitFor([&errors]() { return !errors.isEmpty(); }));
  EXPECT_EQ(QStringList() << unmounted_id + u"|Wrong passphrase"_s, errors);
  lister.MountDeviceAsync(unmounted_id);
  EXPECT_TRUE(WaitFor([&mount_calls]() { return mount_calls() == 2; }));

  lister.StopThread();

}

// Regression test: nothing happened when a device which wasn't mounted was safely removed.
TEST_F(GioListerTest, UnmountedDeviceIsEjected) {

  const QString unmounted_id = UnmountedId(test_volume);
  test_volume_can_eject = true;

  GioLister lister;
  QStringList added;
  QStringList errors;
  QObject context;
  QObject::connect(&lister, &GioLister::DeviceAdded, &context, [&added](const QString &id) { added << id; });
  QObject::connect(&lister, &GioLister::DeviceUnmountFailed, &context, [&errors](const QString &id, const QString &error) { errors << id + u'|' + error; });
  lister.Start();
  ASSERT_TRUE(WaitFor([&added, &unmounted_id]() { return added.contains(unmounted_id); }));
  EXPECT_TRUE(lister.CanUnmountDevice(unmounted_id));

  lister.UnmountDeviceAsync(unmounted_id);
  EXPECT_TRUE(lister.IsUnmountingDevice(unmounted_id));
  EXPECT_TRUE(WaitFor([]() { return WasCalled(u"volume_eject_finish"_s); }));
  EXPECT_TRUE(WaitFor([&lister, &unmounted_id]() { return !lister.IsUnmountingDevice(unmounted_id); }));
  QCoreApplication::processEvents();
  EXPECT_EQ(QStringList(), errors);

  test_unmount_error = "Device is busy";
  test_unmount_error_code = G_IO_ERROR_BUSY;
  lister.UnmountDeviceAsync(unmounted_id);
  EXPECT_TRUE(WaitFor([&errors]() { return !errors.isEmpty(); }));
  EXPECT_EQ(QStringList() << unmounted_id + u"|Device is busy"_s, errors);
  EXPECT_FALSE(lister.IsUnmountingDevice(unmounted_id));

  lister.StopThread();

  EXPECT_EQ(QStringList(), CallsInOtherThread());

}

TEST_F(GioListerTest, DeviceCanOnlyBeUnmountedWhenMountedOrEjectable) {

  const QString unmounted_id = UnmountedId(test_volume);
  const QString mounted_id = u"Gio///test-uuid"_s;

  GioLister lister;
  QStringList added;
  QObject context;
  QObject::connect(&lister, &GioLister::DeviceAdded, &context, [&added](const QString &id) { added << id; });
  lister.Start();
  ASSERT_TRUE(WaitFor([&added, &unmounted_id]() { return added.contains(unmounted_id); }));
  EXPECT_FALSE(lister.CanUnmountDevice(unmounted_id));
  EXPECT_FALSE(lister.CanUnmountDevice(u"unknown"_s));

  test_volume_mounted = true;
  g_signal_emit_by_name(test_monitor, "mount-added", test_mount);
  ASSERT_TRUE(WaitFor([&added, &mounted_id]() { return added.contains(mounted_id); }));
  EXPECT_TRUE(lister.CanUnmountDevice(mounted_id));

  lister.StopThread();

}

// Regression test: the error was only logged when a device could not be unmounted.
TEST_F(GioListerTest, FailedUnmountIsReported) {

  const QString mounted_id = u"Gio///test-uuid"_s;
  test_volume_mounted = true;

  GioLister lister;
  QStringList added;
  QStringList errors;
  QObject::connect(&lister, &GioLister::DeviceAdded, QCoreApplication::instance(), [&added](const QString &id) { added << id; });
  QObject::connect(&lister, &GioLister::DeviceUnmountFailed, QCoreApplication::instance(), [&errors](const QString &id, const QString &error) { errors << id + u'|' + error; });
  lister.Start();
  ASSERT_TRUE(WaitFor([&added, &mounted_id]() { return added.contains(mounted_id); }));

  test_unmount_error = "Device is busy";
  test_unmount_error_code = G_IO_ERROR_BUSY;
  lister.UnmountDeviceAsync(mounted_id);
  EXPECT_TRUE(WaitFor([&errors]() { return !errors.isEmpty(); }));
  EXPECT_EQ(QStringList() << u"Gio///test-uuid|Device is busy"_s, errors);

  // Neither a successful unmount, nor a device which is already unmounted, is an error.
  const QList<const char*> unreported_errors = QList<const char*>() << nullptr << "Not mounted";
  test_unmount_error_code = G_IO_ERROR_NOT_MOUNTED;
  for (const char *unreported_error : unreported_errors) {
    errors.clear();
    {
      QMutexLocker l(&mutex_calls);
      calls.clear();
    }
    test_unmount_error = unreported_error;
    lister.UnmountDeviceAsync(mounted_id);
    EXPECT_TRUE(WaitFor([]() { return WasCalled(u"mount_unmount_finish"_s); }));
    QCoreApplication::processEvents();
    EXPECT_EQ(QStringList(), errors);
  }

  // The device can't be unmounted at all.
  test_mount_can_unmount = false;
  lister.UnmountDeviceAsync(mounted_id);
  EXPECT_TRUE(WaitFor([&errors]() { return !errors.isEmpty(); }));
  EXPECT_EQ(QStringList() << u"Gio///test-uuid|"_s, errors);

  lister.StopThread();

}

// Regression test: when the ID changed, the device was kept with the old ID, so it was not removed when it was unmounted.
TEST_F(GioListerTest, DeviceIsRemovedWhenIdChanged) {

  const QString old_id = u"Gio///1234-ABCD"_s;
  const QString new_id = u"Gio//msdos/1234-ABCD"_s;
  GVolume *volume = CreateVolume(G_VOLUME_IDENTIFIER_KIND_UUID, "1234-ABCD");
  GMount *mount = CreateMount(volume);
  g_object_set_data(G_OBJECT(mount), "has-filesystem", mount);

  GioLister lister;
  QStringList events;
  const auto add_event = [&events](const QString &event, const QString &id) {
    if (id.contains("1234-ABCD"_L1)) events << event + id;
  };
  QObject::connect(&lister, &GioLister::DeviceAdded, QCoreApplication::instance(), [&add_event](const QString &id) { add_event(u"added "_s, id); });
  QObject::connect(&lister, &GioLister::DeviceChanged, QCoreApplication::instance(), [&add_event](const QString &id) { add_event(u"changed "_s, id); });
  QObject::connect(&lister, &GioLister::DeviceRemoved, QCoreApplication::instance(), [&add_event](const QString &id) { add_event(u"removed "_s, id); });
  lister.Start();

  // The file system can't be read at first.
  g_signal_emit_by_name(test_monitor, "mount-added", mount);
  ASSERT_TRUE(WaitFor([&events]() { return events.count() == 1; }));
  EXPECT_EQ(u"added "_s + old_id, events.last());

  g_object_set_data_full(G_OBJECT(mount), "type", g_strdup("msdos"), g_free);
  g_signal_emit_by_name(test_monitor, "mount-changed", mount);
  EXPECT_TRUE(WaitFor([&events]() { return events.count() == 3; }));
  EXPECT_EQ(QStringList() << u"added "_s + old_id << u"removed "_s + old_id << u"added "_s + new_id, events);
  EXPECT_TRUE(lister.DeviceUniqueIDs().contains(new_id));
  EXPECT_FALSE(lister.DeviceUniqueIDs().contains(old_id));
  EXPECT_EQ(1000U, lister.DeviceCapacity(new_id));

  // The ID is the same now, and the volume is removed before the mount, so the device isn't added again.
  events.clear();
  g_signal_emit_by_name(test_monitor, "mount-changed", mount);
  g_object_set_data(G_OBJECT(mount), "volume", nullptr);
  g_signal_emit_by_name(test_monitor, "mount-changed", mount);
  g_signal_emit_by_name(test_monitor, "mount-removed", mount);
  EXPECT_TRUE(WaitFor([&events]() { return events.count() >= 2; }));
  EXPECT_EQ(QStringList() << u"changed "_s + new_id << u"removed "_s + new_id, events);
  EXPECT_FALSE(lister.DeviceUniqueIDs().contains(new_id));
  EXPECT_FALSE(lister.DeviceUniqueIDs().contains(old_id));

  lister.StopThread();

  g_object_unref(mount);
  g_object_unref(volume);

}

// Regression test: the free space was read with the lock held, so the GUI thread waited for a slow device when it read the device data.
TEST_F(GioListerTest, DeviceIsReadWhileFreeSpaceIsUpdated) {

  const QString id = u"Gio//msdos/5678-ABCD"_s;
  GVolume *volume = CreateVolume(G_VOLUME_IDENTIFIER_KIND_UUID, "5678-ABCD");
  GMount *mount = CreateMount(volume);
  g_object_set_data(G_OBJECT(mount), "has-filesystem", mount);
  g_object_set_data_full(G_OBJECT(mount), "type", g_strdup("msdos"), g_free);

  GioLister lister;
  lister.Start();
  g_signal_emit_by_name(test_monitor, "mount-added", mount);
  ASSERT_TRUE(WaitFor([&lister, &id]() { return lister.DeviceUniqueIDs().contains(id); }));
  EXPECT_EQ(500U, lister.DeviceFreeSpace(id));

  const auto update_free_space = [&lister, &id]() {
    std::unique_ptr<QThread> thread(QThread::create([&lister, &id]() { lister.UpdateDeviceFreeSpace(id); }));
    thread->start();
    EXPECT_TRUE(filesystem_info_started.tryAcquire(1, 10000));
    return thread;
  };

  test_block_filesystem_info = true;
  test_filesystem_free = 300;
  std::unique_ptr<QThread> thread = update_free_space();
  // This waited until the free space was read.
  EXPECT_EQ(500U, lister.DeviceFreeSpace(id));
  EXPECT_FALSE(thread->isFinished());
  filesystem_info_continue.release();
  EXPECT_TRUE(thread->wait(10000));
  EXPECT_EQ(300U, lister.DeviceFreeSpace(id));

  // A device which is removed in the meantime isn't added again.
  thread = update_free_space();
  g_signal_emit_by_name(test_monitor, "mount-removed", mount);
  EXPECT_TRUE(WaitFor([&lister, &id]() { return !lister.DeviceUniqueIDs().contains(id); }));
  EXPECT_FALSE(thread->isFinished());
  filesystem_info_continue.release();
  EXPECT_TRUE(thread->wait(10000));
  EXPECT_FALSE(lister.DeviceUniqueIDs().contains(id));

  test_block_filesystem_info = false;
  test_filesystem_free = 500;
  lister.StopThread();

  g_object_unref(mount);
  g_object_unref(volume);

}

// Regression test: the files of the device were read each time the URLs and the icons were requested, which is done in the GUI thread, so a slow device blocked it.
TEST_F(GioListerTest, IpodIsOnlyReadWhenMounted) {

  QTemporaryDir mount_dir;
  ASSERT_TRUE(mount_dir.isValid());
  ASSERT_TRUE(QDir(mount_dir.path()).mkpath(u"iPod_Control/Device"_s));

  const QString id = u"Gio//msdos/90AB-CDEF"_s;
  GVolume *volume = CreateVolume(G_VOLUME_IDENTIFIER_KIND_UUID, "90AB-CDEF");
  GMount *mount = CreateMount(volume, mount_dir.path().toUtf8().constData());
  g_object_set_data(G_OBJECT(mount), "has-filesystem", mount);
  g_object_set_data_full(G_OBJECT(mount), "type", g_strdup("msdos"), g_free);

  GioLister lister;
  lister.Start();
  g_signal_emit_by_name(test_monitor, "mount-added", mount);
  ASSERT_TRUE(WaitFor([&lister, &id]() { return lister.DeviceUniqueIDs().contains(id); }));

  // The result is the same without the files, since they aren't read again.
  ASSERT_TRUE(QDir(mount_dir.filePath(u"iPod_Control"_s)).removeRecursively());
  const QList<QUrl> urls = lister.MakeDeviceUrls(id);
  ASSERT_EQ(2, urls.count());
  for (const QUrl &url : urls) {
    EXPECT_EQ(u"ipod"_s, url.scheme());
    EXPECT_EQ(mount_dir.path(), url.path());
  }
#ifdef HAVE_GPOD
  EXPECT_EQ(u"device-ipod"_s, lister.DeviceIcons(id).value(0).toString());
#endif

  // They are read again when the mount changed.
  g_signal_emit_by_name(test_monitor, "mount-changed", mount);
  EXPECT_TRUE(WaitFor([&lister, &id]() { return lister.MakeDeviceUrls(id).value(0).isLocalFile(); }));

  lister.StopThread();

  g_object_unref(mount);
  g_object_unref(volume);

}

// Regression test: network shares in fstab were listed as devices which aren't mounted.
TEST_F(GioListerTest, NetworkSharesAreNotListed) {

  const QList<GVolume*> network_volumes = {
    CreateVolume(),  // sshfs, GLib has no identifier for it
    CreateVolume(G_VOLUME_IDENTIFIER_KIND_CLASS, "device"),  // sshfs, GVfs
    CreateVolume(G_VOLUME_IDENTIFIER_KIND_CLASS, "network"),  // NFS and CIFS, GVfs
    CreateVolume(G_VOLUME_IDENTIFIER_KIND_NFS_MOUNT, "server:/music"),
    CreateVolume(G_VOLUME_IDENTIFIER_KIND_UNIX_DEVICE, "//server/music"),
    CreateVolume(G_VOLUME_IDENTIFIER_KIND_UUID, "account"),
  };
  g_object_set_data_full(G_OBJECT(network_volumes.last()), G_VOLUME_IDENTIFIER_KIND_CLASS, g_strdup("network"), g_free);

  const QList<GVolume*> device_volumes = {
    CreateVolume(G_VOLUME_IDENTIFIER_KIND_UNIX_DEVICE, "/dev/sdx1"),
    CreateVolume(G_VOLUME_IDENTIFIER_KIND_UUID, "1234-ABCD"),
    CreateVolume(G_VOLUME_IDENTIFIER_KIND_LABEL, "MUSIC"),
  };

  GioLister lister;
  QStringList added;
  QObject::connect(&lister, &GioLister::DeviceAdded, QCoreApplication::instance(), [&added](const QString &id) { added << id; });
  lister.Start();

  for (GVolume *volume : network_volumes) {
    g_signal_emit_by_name(test_monitor, "volume-added", volume);
  }

  // A share which is mounted isn't a device either.
  GMount *network_mount = CreateMount(network_volumes.first());
  g_signal_emit_by_name(test_monitor, "mount-added", network_mount);

  // The devices are added last, so the network shares are handled when the last device is added.
  for (GVolume *volume : device_volumes) {
    g_signal_emit_by_name(test_monitor, "volume-added", volume);
  }
  EXPECT_TRUE(WaitFor([&added, &device_volumes]() { return added.contains(UnmountedId(device_volumes.last())); }));

  for (GVolume *volume : device_volumes) {
    EXPECT_TRUE(added.contains(UnmountedId(volume)));
  }
  for (GVolume *volume : network_volumes) {
    EXPECT_FALSE(added.contains(UnmountedId(volume)));
  }
  EXPECT_FALSE(added.contains(u"Gio///0"_s));

  lister.StopThread();

  g_object_unref(network_mount);
  for (GVolume *volume : network_volumes + device_volumes) {
    g_object_unref(volume);
  }

}

// iPhones and cameras have an identifier like devices have, but they are not supported.
TEST_F(GioListerTest, PhonesAndCamerasAreNotListed) {

  GVolume *iphone = CreateVolume(G_VOLUME_IDENTIFIER_KIND_UUID, "iphone-uuid");
  g_object_set_data_full(G_OBJECT(iphone), "uri", g_strdup("afc://iphone-uuid"), g_free);
  GVolume *camera = CreateVolume(G_VOLUME_IDENTIFIER_KIND_UNIX_DEVICE, "/dev/bus/usb/001/002");
  g_object_set_data_full(G_OBJECT(camera), "uri", g_strdup("gphoto2://Test_Camera"), g_free);
  GVolume *player = CreateVolume(G_VOLUME_IDENTIFIER_KIND_UNIX_DEVICE, "/dev/bus/usb/001/003");
  g_object_set_data_full(G_OBJECT(player), "uri", g_strdup("mtp://Test_Player"), g_free);
  GMount *iphone_mount = CreateMount(iphone);

  GioLister lister;
  QStringList added;
  QObject::connect(&lister, &GioLister::DeviceAdded, QCoreApplication::instance(), [&added](const QString &id) { added << id; });
  lister.Start();

  g_signal_emit_by_name(test_monitor, "volume-added", iphone);
  g_signal_emit_by_name(test_monitor, "volume-added", camera);
  g_signal_emit_by_name(test_monitor, "mount-added", iphone_mount);
  // The player is added last, so the others are handled when it's added.
  g_signal_emit_by_name(test_monitor, "volume-added", player);

  EXPECT_TRUE(WaitFor([&added]() { return added.contains(u"mtp://Test_Player"_s); }));
  EXPECT_TRUE(added.filter(u"afc:"_s).isEmpty());
  EXPECT_TRUE(added.filter(u"gphoto2:"_s).isEmpty());

  lister.StopThread();

  g_object_unref(iphone_mount);
  g_object_unref(player);
  g_object_unref(camera);
  g_object_unref(iphone);

}

#ifdef HAVE_GIO_UNIX
// Regression test: a volume which turned out to not be suitable when it was mounted was still listed as not mounted.
TEST_F(GioListerTest, UnsuitableVolumeIsRemovedWhenMounted) {

  GVolume *volume = CreateVolume(G_VOLUME_IDENTIFIER_KIND_UNIX_DEVICE, "/dev/sdx1");
  // The root file system is an internal mount of the system, which is only known after the file system is read.
  GMount *mount = CreateMount(volume, "/");
  const QString unmounted_id = UnmountedId(volume);

  GioLister lister;
  QStringList added;
  QStringList removed;
  QObject::connect(&lister, &GioLister::DeviceAdded, QCoreApplication::instance(), [&added](const QString &id) { added << id; });
  QObject::connect(&lister, &GioLister::DeviceRemoved, QCoreApplication::instance(), [&removed](const QString &id) { removed << id; });
  lister.Start();

  g_signal_emit_by_name(test_monitor, "volume-added", volume);
  ASSERT_TRUE(WaitFor([&added, &unmounted_id]() { return added.contains(unmounted_id); }));
  ASSERT_TRUE(WaitFor([&added]() { return added.contains(UnmountedId(test_volume)); }));
  const QStringList added_before_mount = added;

  g_signal_emit_by_name(test_monitor, "mount-added", mount);
  EXPECT_TRUE(WaitFor([&removed, &unmounted_id]() { return removed.contains(unmounted_id); }));
  EXPECT_FALSE(lister.DeviceUniqueIDs().contains(unmounted_id));
  EXPECT_EQ(added_before_mount, added);

  lister.StopThread();

  g_object_unref(mount);
  g_object_unref(volume);

}
#endif  // HAVE_GIO_UNIX

}  // namespace
