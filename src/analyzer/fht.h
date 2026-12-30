/*
   Strawberry Music Player
   This file was part of Clementine.
   Copyright 2004, Melchior FRANZ <mfranz@kde.org>
   Copyright 2010, 2014, John Maguire <john.maguire@gmail.com>
   Copyright 2014, Krzysztof Sobiecki <sobkas@gmail.com>
   Copyright 2017, Santiago Gil
   Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>

   Strawberry is free software: you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation, either version 3 of the License, or
   (at your option) any later version.

   Strawberry is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with Strawberry.  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef FHT_H
#define FHT_H

#include <QList>

class FHT {
  const int num_;

  QList<float> buf_vector_;
  QList<float> tab_vector_;
  QList<float> window_vector_;

  float *buf_();
  float *tab_();

  void makeCasTable();
  void makeWindow();

  void _transform(float *p, int n, int k);

 public:
  explicit FHT(uint n);

  ~FHT();
  int size() const;
  void scale(float *p, float d) const;

  void spectrum(float *p);

  void power2(float *p);

  static void transform8(float *p);

  void transform(float *p);
};

#endif  // FHT_H
