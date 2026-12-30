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

#include <functional>

#include <glib.h>
#include <glib-object.h>
#include <gio/gio.h>

#include <QtGlobal>
#include <QCoreApplication>
#include <QMutex>
#include <QMutexLocker>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTest>
#include <QThread>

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
bool test_volume_mounted = false;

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

gboolean FinishTask(GTask *task, const QString &function) {

  AddCall(function);
  g_task_return_boolean(task, TRUE);
  g_object_unref(task);

  return TRUE;

}

void InitVolumeInterface(gpointer iface, gpointer data) {

  Q_UNUSED(data)

  GVolumeIface *volume_iface = static_cast<GVolumeIface*>(iface);
  volume_iface->get_name = [](GVolume *volume) -> char* { Q_UNUSED(volume) AddCall(u"volume_get_name"_s); return g_strdup("Test volume"); };
  volume_iface->get_uuid = [](GVolume *volume) -> char* { Q_UNUSED(volume) AddCall(u"volume_get_uuid"_s); return g_strdup("test-uuid"); };
  volume_iface->get_drive = [](GVolume *volume) -> GDrive* { Q_UNUSED(volume) AddCall(u"volume_get_drive"_s); return nullptr; };
  volume_iface->get_mount = [](GVolume *volume) -> GMount* {
    Q_UNUSED(volume)
    AddCall(u"volume_get_mount"_s);
    return test_volume_mounted ? static_cast<GMount*>(g_object_ref(test_mount)) : nullptr;
  };
  volume_iface->can_eject = [](GVolume *volume) -> gboolean { Q_UNUSED(volume) AddCall(u"volume_can_eject"_s); return FALSE; };
  volume_iface->mount_fn = [](GVolume *volume, GMountMountFlags flags, GMountOperation *operation, GCancellable *cancellable, GAsyncReadyCallback callback, gpointer callback_data) {
    Q_UNUSED(flags)
    Q_UNUSED(operation)
    FinishTask(g_task_new(volume, cancellable, callback, callback_data), u"volume_mount"_s);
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
  mount_iface->get_root = [](GMount *mount) -> GFile* { Q_UNUSED(mount) AddCall(u"mount_get_root"_s); return g_file_new_for_uri("strawberrytest://device/"); };
  mount_iface->get_name = [](GMount *mount) -> char* { Q_UNUSED(mount) AddCall(u"mount_get_name"_s); return g_strdup("Test mount"); };
  mount_iface->get_icon = [](GMount *mount) -> GIcon* { Q_UNUSED(mount) AddCall(u"mount_get_icon"_s); return g_themed_icon_new("drive-removable-media"); };
  mount_iface->get_uuid = [](GMount *mount) -> char* { Q_UNUSED(mount) AddCall(u"mount_get_uuid"_s); return nullptr; };
  mount_iface->get_volume = [](GMount *mount) -> GVolume* { Q_UNUSED(mount) AddCall(u"mount_get_volume"_s); return static_cast<GVolume*>(g_object_ref(test_volume)); };
  mount_iface->get_drive = [](GMount *mount) -> GDrive* { Q_UNUSED(mount) AddCall(u"mount_get_drive"_s); return nullptr; };
  mount_iface->can_eject = [](GMount *mount) -> gboolean { Q_UNUSED(mount) AddCall(u"mount_can_eject"_s); return FALSE; };
  mount_iface->can_unmount = [](GMount *mount) -> gboolean { Q_UNUSED(mount) AddCall(u"mount_can_unmount"_s); return TRUE; };
  mount_iface->unmount_with_operation = [](GMount *mount, GMountUnmountFlags flags, GMountOperation *operation, GCancellable *cancellable, GAsyncReadyCallback callback, gpointer callback_data) {
    Q_UNUSED(flags)
    Q_UNUSED(operation)
    FinishTask(g_task_new(mount, cancellable, callback, callback_data), u"mount_unmount"_s);
  };
  mount_iface->unmount_with_operation_finish = [](GMount *mount, GAsyncResult *result, GError **error) -> gboolean {
    Q_UNUSED(mount)
    AddCall(u"mount_unmount_finish"_s);
    return g_task_propagate_boolean(G_TASK(result), error);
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
    return g_list_append(nullptr, g_object_ref(test_volume));
  };
  volume_monitor_class->get_mounts = [](GVolumeMonitor *monitor) -> GList* { Q_UNUSED(monitor) AddCall(u"monitor_get_mounts"_s); return nullptr; };
  volume_monitor_class->get_volume_for_uuid = [](GVolumeMonitor *monitor, const char *uuid) -> GVolume* { Q_UNUSED(monitor) Q_UNUSED(uuid) return nullptr; };
  volume_monitor_class->get_mount_for_uuid = [](GVolumeMonitor *monitor, const char *uuid) -> GMount* { Q_UNUSED(monitor) Q_UNUSED(uuid) return nullptr; };

}

// Regression test: the volume monitor was created in the thread of the lister, so GVfs updated the mounts in that thread while they were read in the main thread, which crashed.
TEST(GioListerTest, VolumesAndMountsAreOnlyUsedInMainThread) {

  test_volume = static_cast<GVolume*>(g_object_new(RegisterType(G_TYPE_OBJECT, "TestVolume", nullptr, G_TYPE_VOLUME, InitVolumeInterface), nullptr));
  test_mount = static_cast<GMount*>(g_object_new(RegisterType(G_TYPE_OBJECT, "TestMount", nullptr, G_TYPE_MOUNT, InitMountInterface), nullptr));

  // The extension points are registered with the default file system.
  g_vfs_get_default();
  GIOExtensionPoint *extension_point = g_io_extension_point_register(G_VOLUME_MONITOR_EXTENSION_POINT_NAME);
  g_io_extension_point_set_required_type(extension_point, G_TYPE_VOLUME_MONITOR);
  ASSERT_TRUE(g_io_extension_point_implement(G_VOLUME_MONITOR_EXTENSION_POINT_NAME, RegisterType(G_TYPE_VOLUME_MONITOR, "TestVolumeMonitor", InitMonitorClass, G_TYPE_INVALID, nullptr), "strawberrytest", 0));

  const QString unmounted_id = QStringLiteral("Gio/unmounted/%1").arg(reinterpret_cast<qulonglong>(test_volume));
  const QString mounted_id = u"Gio///test-uuid"_s;

  // The other volumes of the system are listed too.
  GioLister lister;
  QStringList added;
  QStringList changed;
  QStringList removed;
  QObject::connect(&lister, &GioLister::DeviceAdded, QCoreApplication::instance(), [&added](const QString &id) { added << id; });
  QObject::connect(&lister, &GioLister::DeviceChanged, QCoreApplication::instance(), [&changed](const QString &id) { changed << id; });
  QObject::connect(&lister, &GioLister::DeviceRemoved, QCoreApplication::instance(), [&removed](const QString &id) { removed << id; });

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

  g_signal_emit_by_name(test_monitor, "mount-removed", test_mount);
  EXPECT_TRUE(WaitFor([&removed, &mounted_id]() { return removed.contains(mounted_id); }));
  EXPECT_FALSE(lister.DeviceUniqueIDs().contains(mounted_id));

  lister.StopThread();

  EXPECT_EQ(QStringList(), CallsInOtherThread());

}

}  // namespace
