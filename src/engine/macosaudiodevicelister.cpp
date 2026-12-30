/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2014, David Sansome <me@davidsansome.com>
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

#include <cstdlib>
#include <memory>
#include <optional>

#include <AvailabilityMacros.h>
#include <CoreAudio/AudioHardware.h>

#include <QString>

#include "includes/scoped_cftyperef.h"
#include "core/logging.h"

#include "macosaudiodevicelister.h"
#include "enginedevice.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// The buffer is allocated with malloc() (the property data can be a variable-length struct), so it must be freed with free() - a default-deleter unique_ptr would call delete and invoke UB.
template<typename T>
using PropertyPtr = std::unique_ptr<T, decltype(&std::free)>;

template<typename T>
PropertyPtr<T> GetProperty(const AudioDeviceID &device_id, const AudioObjectPropertyAddress &address, UInt32 *size_bytes_out = nullptr) {

  UInt32 size_bytes = 0;
  OSStatus status = AudioObjectGetPropertyDataSize(device_id, &address, 0, NULL, &size_bytes);
  if (status != kAudioHardwareNoError) {
    qLog(Warning) << "AudioObjectGetPropertyDataSize failed:" << status;
    return PropertyPtr<T>(nullptr, &std::free);
  }

  PropertyPtr<T> ret(reinterpret_cast<T*>(std::malloc(size_bytes)), &std::free);

  status = AudioObjectGetPropertyData(device_id, &address, 0, NULL, &size_bytes, ret.get());
  if (status != kAudioHardwareNoError) {
    qLog(Warning) << "AudioObjectGetPropertyData failed:" << status;
    return PropertyPtr<T>(nullptr, &std::free);
  }

  if (size_bytes_out) {
    *size_bytes_out = size_bytes;
  }

  return ret;
}

}  // namespace


// Returns the current device ID for the UID, or nothing if the device is not connected.
std::optional<int> MacOsAudioDeviceLister::DeviceIDFromUID(const QString &uid) {

  const AudioObjectPropertyAddress address = {
    kAudioHardwarePropertyTranslateUIDToDevice,
    kAudioObjectPropertyScopeGlobal,
#if defined(MAC_OS_VERSION_12_0) && (MAC_OS_X_VERSION_MIN_REQUIRED >= MAC_OS_VERSION_12_0)
    kAudioObjectPropertyElementMain
#else
    kAudioObjectPropertyElementMaster
#endif
  };

  const ScopedCFTypeRef<CFStringRef> scoped_uid(uid.toCFString());
  const CFStringRef cf_uid = scoped_uid.get();
  AudioDeviceID id = kAudioObjectUnknown;
  UInt32 size_bytes = sizeof(id);
  const OSStatus status = AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, sizeof(cf_uid), &cf_uid, &size_bytes, &id);
  if (status != kAudioHardwareNoError) {
    qLog(Warning) << "Failed to get the audio device ID for" << uid << status;
    return std::nullopt;
  }
  if (id == kAudioObjectUnknown) return std::nullopt;

  return static_cast<int>(id);

}

MacOsAudioDeviceLister::MacOsAudioDeviceLister() : AudioDeviceLister(u"osxaudio"_s, { u"osxaudio"_s, u"osx"_s, u"osxaudiosink"_s }) {}

EngineDeviceList MacOsAudioDeviceLister::ListDevices() {

  AudioObjectPropertyAddress address = {
    kAudioHardwarePropertyDevices,
    kAudioObjectPropertyScopeGlobal,
#if defined(MAC_OS_VERSION_12_0) && (MAC_OS_X_VERSION_MIN_REQUIRED >= MAC_OS_VERSION_12_0)
    kAudioObjectPropertyElementMain
#else
    kAudioObjectPropertyElementMaster
#endif
  };

  UInt32 device_size_bytes = 0;
  auto devices = GetProperty<AudioDeviceID>(kAudioObjectSystemObject, address, &device_size_bytes);
  if (!devices) {
    return EngineDeviceList();
  }
  const UInt32 device_count = device_size_bytes / sizeof(AudioDeviceID);

  address.mScope = kAudioDevicePropertyScopeOutput;
  EngineDeviceList device_list;
  for (UInt32 i = 0; i < device_count; ++i) {
    const AudioDeviceID id = devices.get()[i];

    // Query device name
    address.mSelector = kAudioDevicePropertyDeviceNameCFString;
    auto device_name = GetProperty<CFStringRef>(id, address);
    if (!device_name) {
      continue;
    }
    ScopedCFTypeRef<CFStringRef> scoped_device_name(*device_name.get());

    // Determine if the device is an output device (it is an output device if it has output channels)
    address.mSelector = kAudioDevicePropertyStreamConfiguration;
    auto buffer_list = GetProperty<AudioBufferList>(id, address);
    if (!buffer_list.get() || buffer_list->mNumberBuffers == 0) {
      continue;
    }

    EngineDevice device;
    // The device ID can be another one after the device is reconnected or the computer is restarted, so the UID is saved, the ID is for the settings from before the UID was used.
    AudioObjectPropertyAddress uid_address = address;
    uid_address.mSelector = kAudioDevicePropertyDeviceUID;
    uid_address.mScope = kAudioObjectPropertyScopeGlobal;
    auto device_uid = GetProperty<CFStringRef>(id, uid_address);
    if (device_uid) {
      ScopedCFTypeRef<CFStringRef> scoped_device_uid(*device_uid.get());
      const QString uid = QString::fromCFString(scoped_device_uid.get());
      if (!uid.isEmpty()) device.values << uid;
    }
    device.values << id;
    device.description = QString::fromCFString(*device_name);
    if (device.description.isEmpty()) device.description = "Unknown device "_L1 + QString::number(id);
    device.iconname = device.GuessIconName();
    device_list.append(device);
  }

  return device_list;

}
