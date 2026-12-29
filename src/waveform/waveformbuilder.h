/*
 * Strawberry Music Player
 * Copyright 2026, Strawberry contributors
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

#ifndef WAVEFORMBUILDER_H
#define WAVEFORMBUILDER_H

#include <vector>

#include <QtGlobal>
#include <QByteArray>

class WaveformBuilder {
 public:
  explicit WaveformBuilder();

  static const int kWaveformBaseCount;
  static const char kWaveformMagic[];
  static const quint8 kWaveformVersion;
  static const int kWaveformHeaderBytes;
  static const qint64 kWaveformBlobBytes;

  void AddSamples(const qint16 *samples, const qsizetype count);

  QByteArray Finish(const int count);

  static bool IsValidBlob(const QByteArray &data);

 private:
  void FoldBuckets();

 private:
  std::vector<qint16> bucket_min_;
  std::vector<qint16> bucket_max_;
  qint64 samples_per_bucket_;
  qint64 current_bucket_fill_;
  qint16 current_min_;
  qint16 current_max_;
  float peak_;
};

#endif  // WAVEFORMBUILDER_H
