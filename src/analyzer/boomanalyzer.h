/*
   Strawberry Music Player
   This file was part of Clementine.
   Copyright 2004, Max Howell <max.howell@methylblue.com>
   Copyright 2009-2010, David Sansome <davidsansome@gmail.com>
   Copyright 2010, 2014, John Maguire <john.maguire@gmail.com>
   Copyright 2014-2015, Mark Furneaux <mark@furneaux.ca>
   Copyright 2014, Krzysztof Sobiecki <sobkas@gmail.com>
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

#ifndef BOOMANALYZER_H
#define BOOMANALYZER_H

#include <QObject>

#include "boombaseanalyzer.h"

class QWidget;

class BoomAnalyzer : public BoomBaseAnalyzer {
  Q_OBJECT

 public:
  Q_INVOKABLE explicit BoomAnalyzer(QWidget *parent);

  static const char *kName;

 protected:
  double BarHeight(const float value) const override;
  int MaxBarHeight() const override;
  void DrawCanvas() override;
};

#endif  // BOOMANALYZER_H
