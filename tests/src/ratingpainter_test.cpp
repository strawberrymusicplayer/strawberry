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

#include <QPoint>
#include <QRect>

#include "widgets/ratingpainter.h"

namespace {

constexpr int kStarsWidth = RatingPainter::kStarSize * RatingPainter::kStarCount;

TEST(RatingPainterTest, RatingForPosInWideRect) {

  // The stars are centred.
  const QRect rect(0, 0, kStarsWidth * 2, RatingPainter::kStarSize);
  const int left = kStarsWidth / 2;
  EXPECT_EQ(left, RatingPainter::Contents(rect).left());
  EXPECT_FLOAT_EQ(0.0F, RatingPainter::RatingForPos(QPoint(left - 1, 8), rect));
  EXPECT_FLOAT_EQ(0.2F, RatingPainter::RatingForPos(QPoint(left + RatingPainter::kStarSize, 8), rect));
  EXPECT_FLOAT_EQ(1.0F, RatingPainter::RatingForPos(QPoint(left + kStarsWidth, 8), rect));

}

// Regression test: in a rectangle narrower than the stars, the stars which fit are drawn from the left, but the rating was taken as if all stars were centred, so the rating under the mouse was higher than the star drawn there.
TEST(RatingPainterTest, RatingForPosInNarrowRect) {

  const QRect rect(100, 0, kStarsWidth / 2, RatingPainter::kStarSize);
  EXPECT_EQ(rect, RatingPainter::Contents(rect));
  EXPECT_FLOAT_EQ(0.0F, RatingPainter::RatingForPos(QPoint(100, 8), rect));
  // The middle of the first star is half a star.
  EXPECT_FLOAT_EQ(0.1F, RatingPainter::RatingForPos(QPoint(100 + RatingPainter::kStarSize / 2, 8), rect));
  EXPECT_FLOAT_EQ(0.2F, RatingPainter::RatingForPos(QPoint(100 + RatingPainter::kStarSize, 8), rect));
  // The right edge is the last star which is drawn.
  EXPECT_FLOAT_EQ(0.5F, RatingPainter::RatingForPos(QPoint(100 + (kStarsWidth / 2) - 1, 8), rect));

}

}  // namespace
