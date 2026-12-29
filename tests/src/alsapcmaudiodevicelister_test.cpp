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

#include "engine/alsapcmaudiodevicelister.h"

namespace {

// Regression test: PCMs without the IOID hint, which can be used for both playback and capture, like the PCMs of most sound cards, were not listed.
TEST(AlsaPCMAudioDeviceListerTest, PCMsWithoutDirectionAreOutputs) {

  EXPECT_TRUE(AlsaPCMAudioDeviceLister::IsOutput(nullptr));
  EXPECT_TRUE(AlsaPCMAudioDeviceLister::IsOutput("Output"));
  EXPECT_FALSE(AlsaPCMAudioDeviceLister::IsOutput("Input"));

}

}  // namespace
