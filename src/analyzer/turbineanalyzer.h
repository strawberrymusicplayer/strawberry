/*
   Strawberry Music Player
   This file was part of Clementine.
   Copyright 2003, Stanislav Karchebny <berkus@users.sf.net>
   Copyright 2009-2010, David Sansome <davidsansome@gmail.com>
   Copyright 2014, Krzysztof Sobiecki <sobkas@gmail.com>
   Copyright 2014, John Maguire <john.maguire@gmail.com>
   Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>

   Clementine is free software: you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation, either version 3 of the License, or
   (at your option) any later version.

   Clementine is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with Clementine.  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef TURBINEANALYZER_H
#define TURBINEANALYZER_H

#include "boombaseanalyzer.h"

class QPainter;

class TurbineAnalyzer : public BoomBaseAnalyzer {
  Q_OBJECT

 public:
  Q_INVOKABLE explicit TurbineAnalyzer(QWidget *parent);

  static const char *kName;

 protected:
  double BarHeight(const float value) const override;
  int MaxBarHeight() const override;
  void DrawCanvas() override;
};

#endif  // TURBINEANALYZER_H
