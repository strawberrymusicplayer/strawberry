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

#ifndef EQUALIZERCONSTANTS_H
#define EQUALIZERCONSTANTS_H

// The bands of the equalizer, which are shown by the equalizer and applied by the engine.
namespace EqualizerConstants {

constexpr int kBandCount = 10;

// The center frequency of each band in Hz.
constexpr int kBandFrequencies[kBandCount] = { 60, 170, 310, 600, 1000, 3000, 6000, 12000, 14000, 16000 };

// The sliders of the bands and the preamp go from -100 to 100, which is -24 dB to +12 dB.
constexpr double GainToDecibels(const int gain) {

  return gain < 0 ? static_cast<double>(gain) * 0.24 : static_cast<double>(gain) * 0.12;

}

}  // namespace EqualizerConstants

#endif  // EQUALIZERCONSTANTS_H
