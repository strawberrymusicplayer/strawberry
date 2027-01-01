/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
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

#ifdef HAVE_MTP
#  include <libmtp.h>
#endif

#include <cstdint>
#include <limits>
#include <optional>

#include <AvailabilityMacros.h>
#include <CoreFoundation/CFRunLoop.h>
#include <DiskArbitration/DiskArbitration.h>
#include <IOKit/kext/KextManager.h>
#include <IOKit/IOCFPlugin.h>
#include <IOKit/usb/IOUSBLib.h>
#include <IOKit/storage/IOMedia.h>
#include <IOKit/storage/IOCDMedia.h>

#include <QObject>
#include <QMutex>
#include <QString>
#include <QStringList>
#include <QUrlQuery>
#include <QUrl>
#include <QScopeGuard>

#include "macosdevicelister.h"
#include "scopedioobject.h"
#include "includes/scoped_ptr.h"
#include "includes/scoped_cftyperef.h"
#include "includes/scoped_nsobject.h"
#include "core/logging.h"
#include "core/scoped_nsautorelease_pool.h"

#ifdef HAVE_MTP
#  include "mtpconnection.h"
#endif

#import <AppKit/NSWorkspace.h>
#import <Foundation/NSDictionary.h>
#import <Foundation/NSNotification.h>
#import <Foundation/NSPathUtilities.h>
#import <Foundation/NSString.h>
#import <Foundation/NSURL.h>

using namespace Qt::Literals::StringLiterals;

#ifndef kUSBSerialNumberString
#define kUSBSerialNumberString "USB Serial Number"
#endif

#ifndef kUSBVendorString
#define kUSBVendorString "USB Vendor Name"
#endif

#ifndef kUSBProductString
#define kUSBProductString "USB Product Name"
#endif

// Helpful MTP & USB links:
// Apple USB device interface guide:
// http://developer.apple.com/mac/library/documentation/DeviceDrivers/Conceptual/USBBook/USBDeviceInterfaces/USBDevInterfaces.html
// Example Apple code for requesting a USB device descriptor:
// http://www.opensource.apple.com/source/IOUSBFamily/IOUSBFamily-208.4.5/USBProber/BusProbeClass.m
// Libmtp's detection code:
// http://libmtp.cvs.sourceforge.net/viewvc/libmtp/libmtp/src/libusb-glue.c?view=markup
// Libusb's Mac code:
// http://www.libusb.org/browser/libusb/libusb/os/darwin_usb.c
// Microsoft OS Descriptors:
// http://www.microsoft.com/whdc/connect/usb/os_desc.mspx
// Symbian docs for implementing the device side:
// http://developer.symbian.org/main/documentation/reference/s3/pdk/GUID-3FF0F248-EDF0-5348-BC43-869CE1B5B415.html
// Libgphoto2 MTP detection code:
// http://www.sfr-fresh.com/unix/privat/libgphoto2-2.4.10.1.tar.gz:a/libgphoto2-2.4.10.1/libgphoto2_port/usb/check-mtp-device.c

namespace {
// The size of the Microsoft OS string descriptor: length, type, "MSFT100" in UTF-16, vendor code and padding.
constexpr qsizetype kOSStringDescriptorSize = 18;
#ifdef HAVE_MTP
// The "MTP" ID is the 3 bytes at 0x12 in the feature descriptor.
constexpr qsizetype kOSFeatureDescriptorMinimumSize = 0x12 + 3;
#endif
}  // namespace

#ifdef HAVE_MTP
QSet<MacOsDeviceLister::MTPDevice> MacOsDeviceLister::sMTPDeviceList;
#endif

#ifdef HAVE_MTP
size_t qHash(const MacOsDeviceLister::MTPDevice &mtp_device) {
  return qHash(mtp_device.vendor_id) ^ qHash(mtp_device.product_id);
}
#endif

MacOsDeviceLister::MacOsDeviceLister(QObject *parent) : DeviceLister(parent) {}

MacOsDeviceLister::~MacOsDeviceLister() {

  if (loop_session_) {
    CFRelease(loop_session_);
  }
  const CFRunLoopRef run_loop = run_loop_.exchange(nullptr);
  if (run_loop) {
    CFRelease(run_loop);
  }

}

bool MacOsDeviceLister::Init() {

  ScopedNSAutoreleasePool pool;

#ifdef HAVE_MTP
  // Populate MTP Device list.
  if (sMTPDeviceList.empty()) {
    LIBMTP_device_entry_t *devices = nullptr;
    int num = 0;
    if (LIBMTP_Get_Supported_Devices_List(&devices, &num) != 0) {
      qLog(Warning) << "Failed to get MTP device list";
    }
    else {
      for (int i = 0; i < num; ++i) {
        LIBMTP_device_entry_t device = devices[i];
        MTPDevice mtp_device;
        mtp_device.vendor = QString::fromLatin1(device.vendor);
        mtp_device.vendor_id = device.vendor_id;
        mtp_device.product = QString::fromLatin1(device.product);
        mtp_device.product_id = device.product_id;
        mtp_device.quirks = device.device_flags;
        sMTPDeviceList << mtp_device;
      }
    }

    MTPDevice mtp_device;
    mtp_device.vendor = "SanDisk"_L1;
    mtp_device.vendor_id = 0x781;
    mtp_device.product = "Sansa Clip+"_L1;
    mtp_device.product_id = 0x74d0;

    mtp_device.quirks = 0x2 | 0x4 | 0x40 | 0x4000;
    sMTPDeviceList << mtp_device;
  }
#endif  // HAVE_MTP

  // Retained, because ShutDown() can be called from another thread after this thread has finished, when the run loop of the thread is released.
  const CFRunLoopRef run_loop = CFRunLoopGetCurrent();
  CFRetain(run_loop);
  run_loop_ = run_loop;

  // Register for disk mounts/unmounts.
  loop_session_ = DASessionCreate(kCFAllocatorDefault);
  DARegisterDiskAppearedCallback(loop_session_, kDADiskDescriptionMatchVolumeMountable, &DiskAddedCallback, reinterpret_cast<void*>(this));
  DARegisterDiskDisappearedCallback(loop_session_, nullptr, &DiskRemovedCallback, reinterpret_cast<void*>(this));
  DARegisterDiskDescriptionChangedCallback(loop_session_, kDADiskDescriptionMatchVolumeMountable, kDADiskDescriptionWatchVolumePath, &DiskChangedCallback, reinterpret_cast<void*>(this));
  DASessionScheduleWithRunLoop(loop_session_, run_loop, kCFRunLoopDefaultMode);

  // Register for USB device connection/disconnection.
  IONotificationPortRef notification_port = IONotificationPortCreate(
#if defined(MAC_OS_VERSION_12_0) && (MAC_OS_X_VERSION_MIN_REQUIRED >= MAC_OS_VERSION_12_0)
        kIOMainPortDefault
#else
        kIOMasterPortDefault
#endif
        );
  CFMutableDictionaryRef matching_dict = IOServiceMatching(kIOUSBDeviceClassName);
  // IOServiceAddMatchingNotification decreases reference count.
  CFRetain(matching_dict);
  io_iterator_t it;
  kern_return_t err = IOServiceAddMatchingNotification(
      notification_port,
      kIOFirstMatchNotification,
      matching_dict,
      &USBDeviceAddedCallback,
      reinterpret_cast<void*>(this),
      &it);
  if (err == KERN_SUCCESS) {
    USBDeviceAddedCallback(this, it);
  }
  else {
    qLog(Warning) << "Could not add notification on USB device connection";
  }

  err = IOServiceAddMatchingNotification(
      notification_port,
      kIOTerminatedNotification,
      matching_dict,
      &USBDeviceRemovedCallback,
      reinterpret_cast<void*>(this),
      &it);
  if (err == KERN_SUCCESS) {
    USBDeviceRemovedCallback(this, it);
  }
  else {
    qLog(Warning) << "Could not add notification USB device removal";
  }

  CFRunLoopSourceRef io_source = IONotificationPortGetRunLoopSource(notification_port);
  CFRunLoopAddSource(run_loop, io_source, kCFRunLoopDefaultMode);

  // ShutDown() was called before the run loop was set, so it could not stop it, don't run it.
  // When ShutDown() is called after the run loop was set, it stops it, also if it's not running yet.
  if (!shutdown_requested_.load()) {
    CFRunLoopRun();
  }

  return true;

}

void MacOsDeviceLister::ExitAsync() {

  // Init() blocks this object's thread in CFRunLoopRun() before that thread's Qt event loop ever starts, so a queued cross-thread call (like the base class's Exit()) never gets delivered and exit would hang.
  // Stop the run loop directly instead, which is safe to call from any thread. Once CFRunLoopRun() returns, QThread::run() proceeds to call exec(), so also ask the thread to quit: QThread::quit() marks the thread as should-exit even if called before exec() starts, so exec() returns immediately once it is reached instead of running forever.
  ShutDown();
  if (thread_) {
    thread_->quit();
    thread_->wait();
  }
  Q_EMIT ExitFinished();

}

void MacOsDeviceLister::ShutDown() {

  // Init() may not have run yet (and set run_loop_) if the thread has only just been started, or hasn't started at all, Init() checks this flag after setting run_loop_, so it does not run the run loop.
  shutdown_requested_ = true;

  const CFRunLoopRef run_loop = run_loop_.load();
  if (run_loop) {
    // CFRunLoopStop() does nothing when the run loop is not running yet, the stop is reset when it starts running, so stop it from a block which the run loop runs, also when it starts running later.
    CFRunLoopPerformBlock(run_loop, kCFRunLoopDefaultMode, ^{ CFRunLoopStop(run_loop); });
    CFRunLoopWakeUp(run_loop);
  }

}

// IOKit helpers.
namespace {

// Caller is responsible for calling CFRelease().
CFTypeRef GetUSBRegistryEntry(io_object_t device, CFStringRef key) {

  io_iterator_t it;
  if (IORegistryEntryGetParentIterator(device, kIOServicePlane, &it) == KERN_SUCCESS) {
    io_object_t next;
    while ((next = IOIteratorNext(it))) {
      CFTypeRef registry_entry = reinterpret_cast<CFStringRef>(IORegistryEntryCreateCFProperty(next, key, kCFAllocatorDefault, 0));
      if (registry_entry) {
        IOObjectRelease(next);
        IOObjectRelease(it);
        return registry_entry;
      }

      CFTypeRef ret = GetUSBRegistryEntry(next, key);
      if (ret) {
        IOObjectRelease(next);
        IOObjectRelease(it);
        return ret;
      }

      IOObjectRelease(next);
    }
  }

  IOObjectRelease(it);

  return nullptr;

}

QString GetUSBRegistryEntryString(io_object_t device, CFStringRef key) {

  ScopedCFTypeRef<CFStringRef> registry_string(reinterpret_cast<CFStringRef>(GetUSBRegistryEntry(device, key)));
  if (registry_string) {
    return QString::fromUtf8([reinterpret_cast<NSString*>(registry_string.get()) UTF8String]);
  }

  return QString();

}

NSObject *GetPropertyForDevice(io_object_t device, CFStringRef key) {

  CFMutableDictionaryRef properties;
  kern_return_t ret = IORegistryEntryCreateCFProperties(device, &properties, kCFAllocatorDefault, 0);

  if (ret != KERN_SUCCESS) {
    return nil;
  }

  scoped_nsobject<NSDictionary> dict(reinterpret_cast<NSDictionary*>(properties));  // Takes ownership.
  NSObject *prop = [dict objectForKey:reinterpret_cast<NSString*>(key)];
  if (prop) {
    // The dictionary goes out of scope so we should retain this object.
    [prop retain];
    return prop;
  }

  io_object_t parent;
  ret = IORegistryEntryGetParentEntry(device, kIOServicePlane, &parent);
  if (ret == KERN_SUCCESS) {
    return GetPropertyForDevice(parent, key);
  }

  return nil;

}

int GetUSBDeviceClass(io_object_t device) {

  ScopedCFTypeRef<CFTypeRef> interface_class(IORegistryEntrySearchCFProperty(device, kIOServicePlane, CFSTR(kUSBInterfaceClass), kCFAllocatorDefault, kIORegistryIterateRecursively));
  NSNumber *number = reinterpret_cast<NSNumber*>(interface_class.get());
  if (number) {
    int ret = [number unsignedShortValue];
    return ret;
  }

  return 0;

}

QString GetIconForDevice(io_object_t device) {

  scoped_nsobject<NSDictionary> media_icon(reinterpret_cast<NSDictionary*>(GetPropertyForDevice(device, CFSTR("IOMediaIcon"))));
  if (media_icon) {
    NSString *bundle = reinterpret_cast<NSString*>([media_icon objectForKey:@"CFBundleIdentifier"]);
    NSString *file = reinterpret_cast<NSString*>([media_icon objectForKey:@"IOBundleResourceFile"]);

    scoped_nsobject<NSURL> bundle_url(reinterpret_cast<NSURL*>(KextManagerCreateURLForBundleIdentifier(kCFAllocatorDefault, reinterpret_cast<CFStringRef>(bundle))));

    QString path = QString::fromUtf8([[bundle_url path] UTF8String]);
    path += "/Contents/Resources/"_L1;
    path += QString::fromUtf8([file UTF8String]);
    return path;
  }

  return QString();

}

QString GetSerialForDevice(io_object_t device) {

  const QString serial = GetUSBRegistryEntryString(device, CFSTR(kUSBSerialNumberString));
  if (!serial.isEmpty()) {
    return "USB/"_L1 + serial;
  }

  return QString();

}

// All partitions of a device have the same serial number, so the UUID of the volume is added, otherwise only one of them could be used.
QString AddVolumeUUID(const QString &serial, CFDictionaryRef disk_description) {

  const CFUUIDRef uuid = static_cast<CFUUIDRef>(CFDictionaryGetValue(disk_description, kDADiskDescriptionVolumeUUIDKey));
  if (!uuid) return serial;

  ScopedCFTypeRef<CFStringRef> uuid_string(CFUUIDCreateString(kCFAllocatorDefault, uuid));

  return serial + u'/' + QString::fromCFString(uuid_string.get());

}

#ifdef HAVE_MTP
// The serial number is only read from the device itself, GetPropertyForDevice() also looks in the parents, so it can return the serial number of the hub.
// Devices without a serial number are identified by their vendor and product, otherwise they all have the same serial, and removing any of them removes the others.
QString GetSerialForMTPDevice(io_object_t device, const MacOsDeviceLister::MTPDevice &mtp_device) {

  ScopedCFTypeRef<CFTypeRef> serial_property(IORegistryEntryCreateCFProperty(device, CFSTR(kUSBSerialNumberString), kCFAllocatorDefault, 0));
  const QString serial = QString::fromUtf8([reinterpret_cast<NSString*>(serial_property.get()) UTF8String]);
  if (!serial.isEmpty()) {
    return "MTP/"_L1 + serial;
  }

  return u"MTP/%1:%2"_s.arg(mtp_device.vendor_id, 4, 16, u'0').arg(mtp_device.product_id, 4, 16, u'0');

}
#endif  // HAVE_MTP

QString FindDeviceProperty(const QString &bsd_name, CFStringRef property) {

  ScopedCFTypeRef<DASessionRef> session(DASessionCreate(kCFAllocatorDefault));
  ScopedCFTypeRef<DADiskRef> disk(DADiskCreateFromBSDName(kCFAllocatorDefault, session.get(), bsd_name.toLatin1().constData()));

  ScopedIOObject device(DADiskCopyIOMedia(disk.get()));
  QString ret = GetUSBRegistryEntryString(device.get(), property);

  return ret;

}

}  // namespace

#ifdef HAVE_MTP
// Returns nothing when the device could not be opened, or doesn't report it.
std::optional<quint64> MacOsDeviceLister::GetFreeSpace(const QUrl &url) {

  QMutexLocker l(&libmtp_mutex_);
  MtpConnection connection(url);
  if (!connection.is_valid()) {
    qLog(Warning) << "Error connecting to MTP device, couldn't get device free space";
    return std::nullopt;
  }
  LIBMTP_devicestorage_t *storage = connection.device()->storage;
  quint64 free_bytes = 0;
  while (storage) {
    if (storage->FreeSpaceInBytes == std::numeric_limits<uint64_t>::max()) return std::nullopt;
    free_bytes += storage->FreeSpaceInBytes;
    storage = storage->next;
  }

  return free_bytes;

}

// Returns nothing when the device could not be opened, or doesn't report it.
std::optional<quint64> MacOsDeviceLister::GetCapacity(const QUrl &url) {

  QMutexLocker l(&libmtp_mutex_);
  MtpConnection connection(url);
  if (!connection.is_valid()) {
    qLog(Warning) << "Error connecting to MTP device, couldn't get device capacity";
    return std::nullopt;
  }
  LIBMTP_devicestorage_t *storage = connection.device()->storage;
  quint64 capacity_bytes = 0;
  while (storage) {
    if (storage->MaxCapacity == std::numeric_limits<uint64_t>::max()) return std::nullopt;
    capacity_bytes += storage->MaxCapacity;
    storage = storage->next;
  }
  return capacity_bytes;

}

#endif  // HAVE_MTP

void MacOsDeviceLister::DiskAddedCallback(DADiskRef disk, void *context) {

  MacOsDeviceLister *me = reinterpret_cast<MacOsDeviceLister*>(context);

  scoped_nsobject<NSDictionary> properties(reinterpret_cast<NSDictionary*>(DADiskCopyDescription(disk)));

#ifdef HAVE_AUDIOCD
  NSString *kind = [properties objectForKey:reinterpret_cast<NSString*>(kDADiskDescriptionMediaKindKey)];
  if (kind && strcmp([kind UTF8String], kIOCDMediaClass) == 0) {
    // CD inserted.
    const QString bsd_name = QString::fromLatin1(DADiskGetBSDName(disk));
    {
      QMutexLocker l(&me->devices_mutex_);
      me->cd_devices_ << bsd_name;
    }
    Q_EMIT me->DeviceAdded(bsd_name);
    return;
  }
#endif  // HAVE_AUDIOCD

  NSURL *volume_path = [[properties objectForKey:reinterpret_cast<NSString*>(kDADiskDescriptionVolumePathKey)] copy];

  if (volume_path) {
    ScopedIOObject device(DADiskCopyIOMedia(disk));
    ScopedCFTypeRef<CFStringRef> class_name(IOObjectCopyClass(device.get()));
    if (class_name && CFStringCompare(class_name.get(), CFSTR(kIOMediaClass), 0) == kCFCompareEqualTo) {
      const QString vendor = GetUSBRegistryEntryString(device.get(), CFSTR(kUSBVendorString));
      const QString product = GetUSBRegistryEntryString(device.get(), CFSTR(kUSBProductString));

      CFMutableDictionaryRef cf_properties;
      kern_return_t ret = IORegistryEntryCreateCFProperties(device.get(), &cf_properties, kCFAllocatorDefault, 0);

      if (ret == KERN_SUCCESS) {
        scoped_nsobject<NSDictionary> dict(reinterpret_cast<NSDictionary*>(cf_properties));  // Takes ownership.
        if ([[dict objectForKey:@"Removable"] intValue] == 1) {
          const QString device_serial = GetSerialForDevice(device.get());
          if (!device_serial.isEmpty()) {
            const QString serial = AddVolumeUUID(device_serial, reinterpret_cast<CFDictionaryRef>(properties.get()));
            const QString bsd_name = QString::fromLatin1(DADiskGetBSDName(disk));
            {
              QMutexLocker l(&me->devices_mutex_);
              me->current_devices_[serial] = bsd_name;
            }
            Q_EMIT me->DeviceAdded(serial);
          }
        }
      }
    }
  }

}

void MacOsDeviceLister::DiskRemovedCallback(DADiskRef disk, void *context) {

  MacOsDeviceLister *me = reinterpret_cast<MacOsDeviceLister*>(context);
  // We cannot access the USB tree when the disk is removed but we still get the BSD disk name.

  const QString bsd_name = QString::fromLatin1(DADiskGetBSDName(disk));

  bool cd_removed = false;
  QString removed_serial;
  {
    QMutexLocker l(&me->devices_mutex_);
    cd_removed = me->cd_devices_.remove(bsd_name);
    if (!cd_removed) {
      for (QMap<QString, QString>::iterator it = me->current_devices_.begin(); it != me->current_devices_.end(); ++it) {
        if (it.value() == bsd_name) {
          removed_serial = it.key();
          me->current_devices_.erase(it);
          break;
        }
      }
    }
  }

  if (cd_removed) {
    Q_EMIT me->DeviceRemoved(bsd_name);
  }
  else if (!removed_serial.isEmpty()) {
    Q_EMIT me->DeviceRemoved(removed_serial);
  }

}

// A disk is reported before it's mounted, and only a mounted disk is listed, so the device is added when the disk gets a mount path.
// The path also changes when the volume is renamed, then the device is removed and added again, so a connected device is closed instead of using the old path.
void MacOsDeviceLister::DiskChangedCallback(DADiskRef disk, CFArrayRef keys, void *context) {

  Q_UNUSED(keys)

  MacOsDeviceLister *me = reinterpret_cast<MacOsDeviceLister*>(context);

  // CDs are listed when they are inserted, also when they are not mounted.
  if (me->IsCDDevice(QString::fromLatin1(DADiskGetBSDName(disk)))) return;

  DiskRemovedCallback(disk, context);

  ScopedCFTypeRef<CFDictionaryRef> properties(DADiskCopyDescription(disk));
  if (properties && CFDictionaryContainsKey(properties.get(), kDADiskDescriptionVolumePathKey)) {
    DiskAddedCallback(disk, context);
  }

}

bool DeviceRequest(IOUSBDeviceInterface **dev,
                   quint8 direction,
                   quint8 type,
                   quint8 recipient,
                   quint8 request_code,
                   quint16 value,
                   quint16 index,
                   quint16 length,
                   QByteArray *data) {

  IOUSBDevRequest req;
  req.bmRequestType = USBmakebmRequestType(direction, type, recipient);
  req.bRequest = request_code;
  req.wValue = value;
  req.wIndex = index;
  req.wLength = length;
  data->resize(256);
  req.pData = data->data();
  kern_return_t err = (*dev)->DeviceRequest(dev, &req);
  if (err != kIOReturnSuccess) {
    return false;
  }
  data->resize(req.wLenDone);

  return true;

}

// libmtp finds the device by the bus number from libusb, which is the highest byte of the location ID.
int GetBusNumber(io_object_t device) {

  ScopedCFTypeRef<CFTypeRef> location_id(IORegistryEntryCreateCFProperty(device, CFSTR("locationID"), kCFAllocatorDefault, 0));
  NSNumber *number = reinterpret_cast<NSNumber*>(location_id.get());
  if (!number) {
    return -1;
  }

  return static_cast<int>([number unsignedIntValue] >> 24);

}

void MacOsDeviceLister::USBDeviceAddedCallback(void *refcon, io_iterator_t it) {

  MacOsDeviceLister *me = reinterpret_cast<MacOsDeviceLister*>(refcon);
  Q_UNUSED(me)

  io_object_t object;
  while ((object = IOIteratorNext(it))) {
    ScopedCFTypeRef<CFStringRef> class_name(IOObjectCopyClass(object));
    const QScopeGuard io_object_release = qScopeGuard([object]() { IOObjectRelease(object); });

    if (CFStringCompare(class_name.get(), CFSTR(kIOUSBDeviceClassName), 0) == kCFCompareEqualTo) {

      const int interface_class = GetUSBDeviceClass(object);
      qLog(Debug) << "Interface class:" << interface_class;

#ifdef HAVE_MTP

      NSString *vendor = reinterpret_cast<NSString*>(GetPropertyForDevice(object, CFSTR(kUSBVendorString)));
      NSString *product = reinterpret_cast<NSString*>(GetPropertyForDevice(object, CFSTR(kUSBProductString)));
      NSNumber *vendor_id = reinterpret_cast<NSNumber*>(GetPropertyForDevice(object, CFSTR(kUSBVendorID)));
      NSNumber *product_id = reinterpret_cast<NSNumber*>(GetPropertyForDevice(object, CFSTR(kUSBProductID)));

      MTPDevice mtp_device;
      mtp_device.vendor = QString::fromUtf8([vendor UTF8String]);
      mtp_device.product = QString::fromUtf8([product UTF8String]);
      mtp_device.vendor_id = [vendor_id unsignedShortValue];
      mtp_device.product_id = [product_id unsignedShortValue];
      mtp_device.quirks = 0;

      const QString serial = GetSerialForMTPDevice(object, mtp_device);

      mtp_device.bus = -1;
      mtp_device.address = -1;

      if (mtp_device.vendor_id == kAppleVendorID || // I think we can safely skip Apple products.
          // Blacklist ilok2 as this probe may be breaking it.
          (mtp_device.vendor_id == 0x088e && mtp_device.product_id == 0x5036) ||
          // Blacklist eLicenser
          (mtp_device.vendor_id == 0x0819 && mtp_device.product_id == 0x0101) ||
          // Skip HID devices, printers and hubs.
          interface_class == kUSBHIDInterfaceClass ||
          interface_class == kUSBPrintingInterfaceClass ||
          interface_class == kUSBHubClass) {
        continue;
      }

      NSNumber *addr = reinterpret_cast<NSNumber*>(GetPropertyForDevice(object, CFSTR("USB Address")));
      const int bus = GetBusNumber(object);
      if (!addr || bus == -1) {
        // Failed to get bus or address number.
        continue;
      }
      mtp_device.bus = bus;
      mtp_device.address = [addr intValue];

      // First check the libmtp device list.
      QSet<MTPDevice>::const_iterator it2 = sMTPDeviceList.find(mtp_device);
      if (it2 != sMTPDeviceList.end()) {
        // Fill in quirks flags from libmtp.
        mtp_device.quirks = it2->quirks;
        me->FoundMTPDevice(mtp_device, serial);
        continue;
      }

#endif  // HAVE_MTP

      IOCFPlugInInterface **plugin_interface = nullptr;
      SInt32 score;
      kern_return_t err = IOCreatePlugInInterfaceForService(object, kIOUSBDeviceUserClientTypeID, kIOCFPlugInInterfaceID, &plugin_interface, &score);
      if (err != KERN_SUCCESS) {
        continue;
      }

      IOUSBDeviceInterface **dev = nullptr;
      HRESULT result = (*plugin_interface)->QueryInterface(plugin_interface, CFUUIDGetUUIDBytes(kIOUSBDeviceInterfaceID), reinterpret_cast<LPVOID*>(&dev));

      (*plugin_interface)->Release(plugin_interface);

      if (result || !dev) {
        continue;
      }

      err = (*dev)->USBDeviceOpen(dev);
      if (err != kIOReturnSuccess) {
        continue;
      }

      // Automatically close & release usb device at scope exit.
      const QScopeGuard dev_close_release = qScopeGuard([dev]() {
        (*dev)->USBDeviceClose(dev);
        (*dev)->Release(dev);
      });

      // Request the string descriptor at 0xee.
      // This is a magic string that indicates whether this device supports MTP.
      QByteArray data;
      bool ret = DeviceRequest(dev, kUSBIn, kUSBStandard, kUSBDevice, kUSBRqGetDescriptor, (kUSBStringDesc << 8) | 0xee, 0x0409, 2, &data);
      if (!ret || data.isEmpty()) continue;

      const UInt8 string_len = data[0];

      ret = DeviceRequest(dev, kUSBIn, kUSBStandard, kUSBDevice, kUSBRqGetDescriptor, (kUSBStringDesc << 8) | 0xee, 0x0409, string_len, &data);
      if (!ret || data.size() < kOSStringDescriptorSize) continue;

      // The device actually returned something. That's a good sign.
      // Because this was designed by MS, the characters are in UTF-16 (LE?).
      QString str = QString::fromUtf16(reinterpret_cast<char16_t*>(data.data() + 2), (data.size() / 2) - 2);

#ifdef HAVE_MTP
      if (str.startsWith("MSFT100"_L1)) {
        // We got the OS descriptor!
        char vendor_code = data[16];
        ret = DeviceRequest(dev, kUSBIn, kUSBVendor, kUSBDevice, vendor_code, 0, 4, 256, &data);
        if (!ret || data.size() < kOSFeatureDescriptorMinimumSize || data.at(0) != 0x28) {
          continue;
        }

        if (QString::fromLatin1(data.data() + 0x12, 3) != "MTP"_L1) {
          // Not quite.
          continue;
        }

        // The reply to this isn't checked, like in libmtp, since some MTP devices send an empty reply, or one without the ID.
        ret = DeviceRequest(dev, kUSBIn, kUSBVendor, kUSBDevice, vendor_code, 0, 5, 256, &data);
        if (!ret) continue;

        // Hurray! We made it!
        me->FoundMTPDevice(mtp_device, serial);
      }
#endif  // HAVE_MTP

    }
  }

}

void MacOsDeviceLister::USBDeviceRemovedCallback(void *refcon, io_iterator_t it) {

  MacOsDeviceLister *me = reinterpret_cast<MacOsDeviceLister*>(refcon);
  Q_UNUSED(me)

  io_object_t object;
  while ((object = IOIteratorNext(it))) {
    ScopedCFTypeRef<CFStringRef> class_name(IOObjectCopyClass(object));
    const QScopeGuard io_object_release = qScopeGuard([object]() { IOObjectRelease(object); });

    if (CFStringCompare(class_name.get(), CFSTR(kIOUSBDeviceClassName), 0) == kCFCompareEqualTo) {

#ifdef HAVE_MTP
      NSString *vendor = reinterpret_cast<NSString*>(GetPropertyForDevice(object, CFSTR(kUSBVendorString)));
      NSString *product = reinterpret_cast<NSString*>(GetPropertyForDevice(object, CFSTR(kUSBProductString)));
      NSNumber *vendor_id = reinterpret_cast<NSNumber*>(GetPropertyForDevice(object, CFSTR(kUSBVendorID)));
      NSNumber *product_id = reinterpret_cast<NSNumber*>(GetPropertyForDevice(object, CFSTR(kUSBProductID)));

      MTPDevice mtp_device;
      mtp_device.vendor = QString::fromUtf8([vendor UTF8String]);
      mtp_device.product = QString::fromUtf8([product UTF8String]);
      mtp_device.vendor_id = [vendor_id unsignedShortValue];
      mtp_device.product_id = [product_id unsignedShortValue];

      me->RemovedMTPDevice(GetSerialForMTPDevice(object, mtp_device));
#endif // HAVE_MTP

    }
  }

}

#ifdef HAVE_MTP

void MacOsDeviceLister::RemovedMTPDevice(const QString &serial) {

  qsizetype count = 0;
  {
    QMutexLocker l(&devices_mutex_);
    count = mtp_devices_.remove(serial);
  }
  if (count) {
    qLog(Debug) << "MTP device removed:" << serial;
    Q_EMIT DeviceRemoved(serial);
  }

}

void MacOsDeviceLister::FoundMTPDevice(const MTPDevice &device, const QString &serial) {

  qLog(Debug) << "New MTP device detected!" << device.bus << device.address;

  {
    QMutexLocker l(&devices_mutex_);
    mtp_devices_[serial] = device;
  }

  // The capacity and free space are read without holding devices_mutex_, since libmtp is slow and has its own mutex.
  const QList<QUrl> urls = MakeDeviceUrls(serial);
  const quint64 capacity = GetCapacity(urls[0]).value_or(0);
  const quint64 free_space = GetFreeSpace(urls[0]).value_or(0);

  {
    QMutexLocker l(&devices_mutex_);
    QMap<QString, MTPDevice>::iterator it = mtp_devices_.find(serial);
    if (it != mtp_devices_.end()) {
      it->capacity = capacity;
      it->free_space = free_space;
    }
  }

  Q_EMIT DeviceAdded(serial);

}

bool IsMTPSerial(const QString &serial) { return serial.startsWith("MTP"_L1); }

#endif  // HAVE_MTP

bool MacOsDeviceLister::IsCDDevice(const QString &serial) const {

  QMutexLocker l(&devices_mutex_);
  return cd_devices_.contains(serial);

}

// Returns a copy of the BSD name, so DiskArbitration and IOKit can be called without holding devices_mutex_.
// The serial of a CD is its BSD name, an unknown serial gives an empty name instead of adding it to the map.
QString MacOsDeviceLister::BSDName(const QString &serial) const {

  QMutexLocker l(&devices_mutex_);
  if (cd_devices_.contains(serial)) return serial;
  return current_devices_.value(serial);

}

#ifdef HAVE_MTP
// Returns a copy of the MTP device, an unknown serial gives an empty device instead of adding it to the map.
MacOsDeviceLister::MTPDevice MacOsDeviceLister::MTPDeviceForSerial(const QString &serial) const {

  QMutexLocker l(&devices_mutex_);
  return mtp_devices_.value(serial);

}
#endif  // HAVE_MTP

// Devices were saved without the UUID of the volume by older versions.
QString MacOsDeviceLister::OldUniqueId(const QString &id) const {

  if (!id.startsWith("USB/"_L1)) return QString();

  const qsizetype uuid_index = id.lastIndexOf(u'/');

  return uuid_index > 3 ? id.left(uuid_index) : QString();

}

QString MacOsDeviceLister::MakeFriendlyName(const QString &serial) {

#ifdef HAVE_MTP
  if (IsMTPSerial(serial)) {
    const MTPDevice mtp_device = MTPDeviceForSerial(serial);
    if (mtp_device.vendor.isEmpty()) {
      return mtp_device.product;
    }
    else {
      return mtp_device.vendor + QLatin1Char(' ') + mtp_device.product;
    }
  }
#endif  // HAVE_MTP

  const QString bsd_name = BSDName(serial);
  ScopedCFTypeRef<DASessionRef> session(DASessionCreate(kCFAllocatorDefault));
  ScopedCFTypeRef<DADiskRef> disk(DADiskCreateFromBSDName(kCFAllocatorDefault, session.get(), bsd_name.toLatin1().constData()));

  if (IsCDDevice(serial)) {
    scoped_nsobject<NSDictionary> properties(reinterpret_cast<NSDictionary*>(DADiskCopyDescription(disk.get())));
    NSString *device_name = reinterpret_cast<NSString*>([properties.get() objectForKey:reinterpret_cast<NSString*>(kDADiskDescriptionMediaNameKey)]);

    return QString::fromUtf8([device_name UTF8String]);
  }

  ScopedIOObject device(DADiskCopyIOMedia(disk));

  const QString vendor = GetUSBRegistryEntryString(device.get(), CFSTR(kUSBVendorString));
  const QString product = GetUSBRegistryEntryString(device.get(), CFSTR(kUSBProductString));

  if (vendor.isEmpty()) {
    return product;
  }

  return vendor + QLatin1Char(' ') + product;

}

QList<QUrl> MacOsDeviceLister::MakeDeviceUrls(const QString &serial) {

#ifdef HAVE_MTP
  if (IsMTPSerial(serial)) {
    const MTPDevice mtp_device = MTPDeviceForSerial(serial);
    // The URL scheme is the one MtpDevice handles, with the gphoto2 scheme DeviceManager didn't find a device class for it, and took it as built without libmtp.
    const QString str = QString::asprintf("mtp://usb-%d-%d/", mtp_device.bus, mtp_device.address);
    QUrlQuery url_query;
    url_query.addQueryItem(u"vendor"_s, mtp_device.vendor);
    url_query.addQueryItem(u"vendor_id"_s, QString::number(mtp_device.vendor_id));
    url_query.addQueryItem(u"product"_s, mtp_device.product);
    url_query.addQueryItem(u"product_id"_s, QString::number(mtp_device.product_id));
    url_query.addQueryItem(u"quirks"_s, QString::number(mtp_device.quirks));
    QUrl url(str);
    url.setQuery(url_query);
    return QList<QUrl>() << url;
  }
#endif  // HAVE_MTP

  if (IsCDDevice(serial)) {
    return QList<QUrl>() << QUrl(u"cdda:///dev/r"_s + serial);
  }

  const QString bsd_name = BSDName(serial);
  ScopedCFTypeRef<DASessionRef> session(DASessionCreate(kCFAllocatorDefault));
  ScopedCFTypeRef<DADiskRef> disk(DADiskCreateFromBSDName(kCFAllocatorDefault, session.get(), bsd_name.toLatin1().constData()));

  scoped_nsobject<NSDictionary> properties(reinterpret_cast<NSDictionary*>(DADiskCopyDescription(disk.get())));
  scoped_nsobject<NSURL> volume_path([[properties objectForKey:reinterpret_cast<NSString*>(kDADiskDescriptionVolumePathKey)] copy]);

  const QString path = QString::fromUtf8([[volume_path path] UTF8String]);
  const QUrl ret = MakeUrlFromLocalPath(path, IsIpod(path));

  return QList<QUrl>() << ret;

}

QStringList MacOsDeviceLister::DeviceUniqueIDs() {

  QMutexLocker l(&devices_mutex_);

#ifdef HAVE_MTP
  return current_devices_.keys() + mtp_devices_.keys();
#else
  return current_devices_.keys();
#endif

}

QVariantList MacOsDeviceLister::DeviceIcons(const QString &serial) {

#ifdef HAVE_MTP
  if (IsMTPSerial(serial)) {
    return QVariantList();
  }
#endif  // HAVE_MTP

  if (IsCDDevice(serial)) {
    return QVariantList() << u"media-optical"_s;
  }

  const QString bsd_name = BSDName(serial);
  ScopedCFTypeRef<DASessionRef> session(DASessionCreate(kCFAllocatorDefault));
  ScopedCFTypeRef<DADiskRef> disk(DADiskCreateFromBSDName(kCFAllocatorDefault, session.get(), bsd_name.toLatin1().constData()));

  ScopedIOObject device(DADiskCopyIOMedia(disk.get()));
  const QString icon = GetIconForDevice(device.get());

  scoped_nsobject<NSDictionary> properties(reinterpret_cast<NSDictionary*>(DADiskCopyDescription(disk)));
  scoped_nsobject<NSURL> volume_path([[properties objectForKey:reinterpret_cast<NSString*>(kDADiskDescriptionVolumePathKey)] copy]);

  const QString path = QString::fromUtf8([[volume_path path] UTF8String]);

  QVariantList ret;
  ret << GuessIconForPath(path);
  ret << GuessIconForModel(DeviceManufacturer(serial), DeviceModel(serial));
  if (!icon.isEmpty()) {
    ret << icon;
  }

  return ret;

}

QString MacOsDeviceLister::DeviceManufacturer(const QString &serial) {

#ifdef HAVE_MTP
  if (IsMTPSerial(serial)) {
    return MTPDeviceForSerial(serial).vendor;
  }
#endif  // HAVE_MTP

  return FindDeviceProperty(BSDName(serial), CFSTR(kUSBVendorString));

}

QString MacOsDeviceLister::DeviceModel(const QString &serial) {

#ifdef HAVE_MTP
  if (IsMTPSerial(serial)) {
    return MTPDeviceForSerial(serial).product;
  }
#endif  // HAVE_MTP

  return FindDeviceProperty(BSDName(serial), CFSTR(kUSBProductString));

}

quint64 MacOsDeviceLister::DeviceCapacity(const QString &serial) {

#ifdef HAVE_MTP
  if (IsMTPSerial(serial)) {
    return MTPDeviceForSerial(serial).capacity;
  }
#endif  // HAVE_MTP

  const QString bsd_name = BSDName(serial);
  ScopedCFTypeRef<DASessionRef> session(DASessionCreate(kCFAllocatorDefault));
  ScopedCFTypeRef<DADiskRef> disk(DADiskCreateFromBSDName(kCFAllocatorDefault, session.get(), bsd_name.toLatin1().constData()));

  io_object_t device = DADiskCopyIOMedia(disk);

  NSNumber *capacity = reinterpret_cast<NSNumber*>(GetPropertyForDevice(device, CFSTR("Size")));

  const quint64 ret = [capacity unsignedLongLongValue];

  IOObjectRelease(device);

  return ret;

}

quint64 MacOsDeviceLister::DeviceFreeSpace(const QString &serial) {

#ifdef HAVE_MTP
  if (IsMTPSerial(serial)) {
    return MTPDeviceForSerial(serial).free_space;
  }
#endif  // HAVE_MTP

  const QString bsd_name = BSDName(serial);
  ScopedCFTypeRef<DASessionRef> session(DASessionCreate(kCFAllocatorDefault));
  ScopedCFTypeRef<DADiskRef> disk(DADiskCreateFromBSDName(kCFAllocatorDefault, session.get(), bsd_name.toLatin1().constData()));

  scoped_nsobject<NSDictionary> properties(reinterpret_cast<NSDictionary*>(DADiskCopyDescription(disk)));
  scoped_nsobject<NSURL> volume_path([[properties objectForKey:reinterpret_cast<NSString*>(kDADiskDescriptionVolumePathKey)] copy]);

  NSNumber *value = nil;
  NSError *error = nil;
  if ([volume_path getResourceValue:&value forKey: NSURLVolumeAvailableCapacityKey error: &error] && value) {
    return [value unsignedLongLongValue];
  }
  return 0;

}

QVariantMap MacOsDeviceLister::DeviceHardwareInfo(const QString &serial){
  Q_UNUSED(serial);
  return QVariantMap();
}

bool MacOsDeviceLister::AskForScan(const QString &serial) const {
  return !IsCDDevice(serial);
}

void MacOsDeviceLister::UnmountDeviceAsync(const QString &serial) {

  // Init() blocks this object's thread in CFRunLoopRun(), so the base class's queued call to UnmountDevice() is never delivered.
  // Run it on the CoreFoundation run loop instead, which also delivers the DiskArbitration callbacks for loop_session_.
  // Init() sets the run loop before it registers for devices, so a device can't be unmounted before it's set.
  const CFRunLoopRef run_loop = run_loop_.load();
  if (!run_loop) {
    qLog(Warning) << "Cannot unmount" << serial << "before the device lister is initialized";
    return;
  }

  if (!DeviceUnmountStarted(serial)) return;

  const QString id = serial;
  CFRunLoopPerformBlock(run_loop, kCFRunLoopDefaultMode, ^{
    if (!UnmountDevice(id)) DeviceUnmountFinished(id);
  });
  CFRunLoopWakeUp(run_loop);

}

bool MacOsDeviceLister::UnmountDevice(const QString &serial) {

#ifdef HAVE_MTP
  if (IsMTPSerial(serial)) return false;
#endif

  const QString bsd_name = BSDName(serial);
  if (bsd_name.isEmpty()) {
    qLog(Warning) << "Cannot unmount unknown device" << serial;
    return false;
  }

  ScopedCFTypeRef<DADiskRef> disk(DADiskCreateFromBSDName(kCFAllocatorDefault, loop_session_, bsd_name.toLatin1().constData()));
  if (!disk) {
    qLog(Warning) << "Cannot unmount" << serial << bsd_name;
    Q_EMIT DeviceUnmountFailed(serial, QString());
    return false;
  }

  // All volumes of a CD must be unmounted to eject it, a CD with audio and data has more than one.
  DADiskUnmount(disk, IsCDDevice(serial) ? kDADiskUnmountOptionWhole : kDADiskUnmountOptionDefault, &DiskUnmountCallback, new UnmountRequest{this, serial});

  return true;

}

// A CD is listed until it's ejected, also when it isn't mounted.
// The device can already be removed when this is called, since the unmount is noticed too, so the ID is taken from the request.
void MacOsDeviceLister::DiskUnmountCallback(DADiskRef disk, DADissenterRef dissenter, void *context) {

  ScopedPtr<UnmountRequest> request(reinterpret_cast<UnmountRequest*>(context));
  MacOsDeviceLister *me = request->lister;
  const bool is_cd = me->IsCDDevice(QString::fromLatin1(DADiskGetBSDName(disk)));

  if (dissenter && !(is_cd && DADissenterGetStatus(dissenter) == kDAReturnNotMounted)) {
    me->UnmountFailed(request->id, dissenter);
  }
  else if (is_cd) {
    DADiskEject(disk, kDADiskEjectOptionDefault, &DiskEjectCallback, request.release());
  }
  else {
    DiskRemovedCallback(disk, me);
    me->DeviceUnmountFinished(request->id);
  }

}

void MacOsDeviceLister::DiskEjectCallback(DADiskRef disk, DADissenterRef dissenter, void *context) {

  const ScopedPtr<UnmountRequest> request(reinterpret_cast<UnmountRequest*>(context));
  MacOsDeviceLister *me = request->lister;

  if (dissenter) {
    me->UnmountFailed(request->id, dissenter);
  }
  else {
    DiskRemovedCallback(disk, me);
    me->DeviceUnmountFinished(request->id);
  }

}

void MacOsDeviceLister::UnmountFailed(const QString &id, DADissenterRef dissenter) {

  const QString error = QString::fromCFString(DADissenterGetStatusString(dissenter));
  qLog(Warning) << "Could not unmount or eject" << id << error;

  DeviceUnmountFinished(id);
  Q_EMIT DeviceUnmountFailed(id, error);

}

// An MTP device only allows one connection at a time, so the free space can't be read by UpdateDeviceFreeSpace() while the device is open.
void MacOsDeviceLister::SetDeviceFreeSpace(const QString &serial, const quint64 free_space) {

#ifdef HAVE_MTP
  if (IsMTPSerial(serial)) {
    QMutexLocker l(&devices_mutex_);
    QMap<QString, MTPDevice>::iterator it = mtp_devices_.find(serial);
    if (it != mtp_devices_.end()) {
      it->free_space = free_space;
    }
  }
#else
  Q_UNUSED(free_space)
#endif

  Q_EMIT DeviceChanged(serial);

}

void MacOsDeviceLister::UpdateDeviceFreeSpace(const QString &serial) {

#ifdef HAVE_MTP
  if (IsMTPSerial(serial)) {
    bool known_device = false;
    {
      QMutexLocker l(&devices_mutex_);
      known_device = mtp_devices_.contains(serial);
    }
    if (known_device) {
      const QList<QUrl> urls = MakeDeviceUrls(serial);
      const std::optional<quint64> free_space = GetFreeSpace(urls[0]);
      QMutexLocker l(&devices_mutex_);
      QMap<QString, MTPDevice>::iterator it = mtp_devices_.find(serial);
      if (free_space && it != mtp_devices_.end()) {
        it->free_space = *free_space;
      }
    }
  }
#endif

  Q_EMIT DeviceChanged(serial);

}
