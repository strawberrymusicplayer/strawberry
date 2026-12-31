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

#include "fht.h"

#include <algorithm>
#include <cmath>

#include <QList>
#include <QtMath>

// Prepares the transform for data sets with 2^n numbers, where n should be at least 3.
// Values of more than 3 need a trigonometry table, see makeCasTable().
FHT::FHT(uint n) : num_((n < 3) ? 0 : 1 << n) {

  if (n > 3) {
    buf_vector_.resize(num_);
    tab_vector_.resize(num_ * 2);
    makeCasTable();
  }

  makeWindow();

}

FHT::~FHT() = default;

int FHT::size() const { return num_; }

float *FHT::buf_() { return buf_vector_.data(); }
float *FHT::tab_() { return tab_vector_.data(); }

// Creates a table of "cas" (cosine and sine) values.
// It's only done in the constructor, which saves calculating the same values over and over while transforming.
void FHT::makeCasTable() {

  float *costab = tab_();
  float *sintab = tab_() + num_ / 2 + 1;

  for (int ul = 0; ul < num_; ul++) {
    double d = M_PI * static_cast<double>(ul) / (static_cast<double>(num_) / 2.0);
    *costab = *sintab = static_cast<float>(cos(d));

    costab += 2;
    sintab += 2;
    if (sintab > tab_() + num_ * 2) sintab = tab_() + 1;
  }

}

// Creates a Hann window, scaled so it doesn't change the level of a tone.
void FHT::makeWindow() {

  window_vector_.resize(num_);
  for (int i = 0; i < num_; ++i) {
    window_vector_[i] = static_cast<float>(1.0 - cos(2.0 * M_PI * i / num_));
  }

}

void FHT::scale(float *p, float d) const {
  for (int i = 0; i < (num_ / 2); i++) *p++ *= d;
}

// Fourier spectrum.
void FHT::spectrum(float *p) {

  power2(p);
  for (int i = 0; i < (num_ / 2); i++, p++) {
    *p = static_cast<float>(sqrt(*p / 2));
  }

}

// Calculates an FFT power spectrum with doubled values as a result, the values need to be multiplied by 0.5 to be exact.
// Note that there are only 2^(n-1) power values for a data set of 2^n input values.
// This is the fastest transform.
// The samples are faded in and out with the window first, otherwise a tone which doesn't match one of the frequencies is spread over many of them, since the samples are cut off in the middle of a wave.
void FHT::power2(float *p) {

  for (int i = 0; i < num_; ++i) {
    p[i] *= window_vector_.at(i);
  }

  _transform(p, num_, 0);

  *p = static_cast<float>(2 * pow(*p, 2));
  p++;

  float *q = p + num_ - 2;
  for (int i = 1; i < (num_ / 2); i++) {
    *p = static_cast<float>(pow(*p, 2) + pow(*q, 2));
    p++;
    q--;
  }

}

void FHT::transform(float *p) {

  if (num_ == 8) {
    transform8(p);
  }
  else {
    _transform(p, num_, 0);
  }

}

// Discrete Hartley transform of data sets with 8 values.
void FHT::transform8(float *p) {

  float a = 0.0, b = 0.0, c = 0.0, d = 0.0, e = 0.0, f = 0.0, g = 0.0, h = 0.0, b_f2 = 0.0, d_h2 = 0.0;
  float a_c_eg = 0.0, a_ce_g = 0.0, ac_e_g = 0.0, aceg = 0.0, b_df_h = 0.0, bdfh = 0.0;

  a = *p++, b = *p++, c = *p++, d = *p++;
  e = *p++, f = *p++, g = *p++, h = *p;
  b_f2 = (b - f) * static_cast<float>(M_SQRT2);
  d_h2 = (d - h) * static_cast<float>(M_SQRT2);

  a_c_eg = a - c - e + g;
  a_ce_g = a - c + e - g;
  ac_e_g = a + c - e - g;
  aceg = a + c + e + g;

  b_df_h = b - d + f - h;
  bdfh = b + d + f + h;

  *p = a_c_eg - d_h2;
  *--p = a_ce_g - b_df_h;
  *--p = ac_e_g - b_f2;
  *--p = aceg - bdfh;
  *--p = a_c_eg + d_h2;
  *--p = a_ce_g + b_df_h;
  *--p = ac_e_g + b_f2;
  *--p = aceg + bdfh;

}

// Recursive in-place Hartley transform, for internal use only.
void FHT::_transform(float *p, int n, int k) {

  // n <= 8 also covers the degenerate num_ == 0 case (constructed with n < 3), which would otherwise recurse infinitely and divide by zero below.
  if (n <= 8) {
    if (n == 8) {
      transform8(p + k);
    }
    return;
  }

  int i = 0, j = 0, ndiv2 = n / 2;
  float a = 0.0, *t1 = nullptr, *t2 = nullptr, *t3 = nullptr, *t4 = nullptr, *ptab = nullptr, *pp = nullptr;

  for (i = 0, t1 = buf_(), t2 = buf_() + ndiv2, pp = &p[k]; i < ndiv2; i++)
    *t1++ = *pp++, *t2++ = *pp++;

  std::copy(buf_(), buf_() + n, p + k);

  _transform(p, ndiv2, k);
  _transform(p, ndiv2, k + ndiv2);

  j = num_ / ndiv2 - 1;
  t1 = buf_();
  t2 = t1 + ndiv2;
  t3 = p + k + ndiv2;
  ptab = tab_();
  pp = p + k;

  a = *ptab++ * *t3++;
  a += *ptab * *pp;
  ptab += j;

  *t1++ = *pp + a;
  *t2++ = *pp++ - a;

  for (i = 1, t4 = p + k + n; i < ndiv2; i++, ptab += j) {
    a = *ptab++ * *t3++;
    a += *ptab * *--t4;

    *t1++ = *pp + a;
    *t2++ = *pp++ - a;
  }

  std::copy(buf_(), buf_() + n, p + k);

}
