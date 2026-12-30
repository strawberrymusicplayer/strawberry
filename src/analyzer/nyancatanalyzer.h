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

#ifndef NYANCATANALYZER_H
#define NYANCATANALYZER_H

#include <QObject>
#include <QPixmap>

#include "rainbowbaseanalyzer.h"

class QWidget;

class NyanCatAnalyzer : public RainbowBaseAnalyzer {
  Q_OBJECT

 public:
  Q_INVOKABLE explicit NyanCatAnalyzer(QWidget *parent);

  static const char *kName;

 protected:
  const QPixmap &pixmap() const override { return pixmap_; }
  int picture_width() const override { return kPictureWidth; }
  int picture_height() const override { return kPictureHeight; }
  int sleeping_height() const override { return kSleepingHeight; }
  int frame_count() const override { return kFrameCount; }
  int rainbow_height() const override { return kRainbowHeight; }
  int rainbow_overlap() const override { return kRainbowOverlap; }

 private:
  static constexpr int kPictureWidth = 34;
  static constexpr int kPictureHeight = 21;
  static constexpr int kSleepingHeight = 24;
  static constexpr int kFrameCount = 6;
  static constexpr int kRainbowHeight = 21;
  static constexpr int kRainbowOverlap = 13;

  QPixmap pixmap_;
};

#endif  // NYANCATANALYZER_H
