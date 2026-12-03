/*
 * Strawberry Music Player
 * Copyright 2021-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef ALSAPCMAUDIODEVICELISTER_H
#define ALSAPCMAUDIODEVICELISTER_H

#include "config.h"

#include "audiodevicelister.h"
#include "enginedevice.h"

class AlsaPCMAudioDeviceLister : public AudioDeviceLister {
 public:
  explicit AlsaPCMAudioDeviceLister();

  bool Initialize() override { return true; }
  EngineDeviceList ListDevices() override;

  // Returns whether a PCM with the IOID hint can be used for playback, PCMs without the hint can be used for both playback and capture.
  static bool IsOutput(const char *hint_io);

 private:
  Q_DISABLE_COPY(AlsaPCMAudioDeviceLister)
};

#endif  // ALSAPCMAUDIODEVICELISTER_H
