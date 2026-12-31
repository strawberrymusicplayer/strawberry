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

#include <QWidget>
#include <QPixmap>

#include "rainbowbaseanalyzer.h"
#include "rainbowdashanalyzer.h"

using namespace Qt::Literals::StringLiterals;

const char *RainbowDashAnalyzer::kName = "Rainbow Dash analyzer";

RainbowDashAnalyzer::RainbowDashAnalyzer(QWidget *parent)
    : RainbowBaseAnalyzer(parent),
      pixmap_(u":/pictures/rainbowdash.png"_s) {}
