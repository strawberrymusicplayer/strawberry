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

#include "gtest_include.h"

#include <QByteArray>
#include <QDataStream>
#include <QIODevice>
#include <QList>
#include <QStandardItemModel>
#include <QtMath>

#include "widgets/stretchheaderview.h"

namespace {

constexpr int kMagicNumber = 0x502C9510;
constexpr int kColumns = 3;

}  // namespace

// At file scope, since it's a friend of StretchHeaderView.
class StretchHeaderViewTest : public ::testing::Test {
 protected:
  StretchHeaderViewTest() : model_(1, kColumns), header_(Qt::Horizontal) {
    header_.setModel(&model_);
  }

  bool AllColumnsVisible() const {

    for (int i = 0; i < kColumns; ++i) {
      if (header_.isSectionHidden(i)) return false;
    }
    return true;

  }

  bool ColumnWidthsFinite() const {

    for (const StretchHeaderView::ColumnWidthType column_width : header_.column_widths_) {
      if (!qIsFinite(column_width)) return false;
    }
    return true;

  }

  QStandardItemModel model_;
  StretchHeaderView header_;
};

namespace {

// Regression test: the proportional widths were the section sizes divided by the width of the header, which is 0 when the playlist is collapsed, so they were not finite.
TEST_F(StretchHeaderViewTest, StretchEnabledWithoutWidth) {

  // Like when the playlist is collapsed.
  header_.resize(0, 20);
  ASSERT_EQ(0, header_.width());
  header_.SetStretchEnabled(true);
  EXPECT_TRUE(ColumnWidthsFinite());

}

// Regression test: the state was restored also when it was cut off, so the columns which couldn't be read were hidden.
TEST_F(StretchHeaderViewTest, TruncatedStateIsNotRestored) {

  const QByteArray state = header_.SaveState();
  ASSERT_TRUE(header_.RestoreState(state));
  ASSERT_TRUE(AllColumnsVisible());

  EXPECT_FALSE(header_.RestoreState(state.left(state.size() / 2)));
  EXPECT_TRUE(AllColumnsVisible());
  EXPECT_FALSE(header_.is_stretch_enabled());

}

// Regression test: a state without visible columns was restored, so all the columns were hidden.
TEST_F(StretchHeaderViewTest, StateWithoutVisibleColumnsIsNotRestored) {

  QByteArray state;
  QDataStream s(&state, QIODevice::WriteOnly);
  s.setVersion(QDataStream::Qt_5_12);
  s << kMagicNumber;
  s << true;
  s << QList<int>{0, 1, 2};
  s << QList<int>{100, 100, 100};
  s << QList<int>();
  s << QList<StretchHeaderView::ColumnWidthType>{0.3, 0.3, 0.4};
  s << static_cast<int>(Qt::AscendingOrder);
  s << 0;

  EXPECT_FALSE(header_.RestoreState(state));
  EXPECT_TRUE(AllColumnsVisible());
  EXPECT_FALSE(header_.is_stretch_enabled());

}

}  // namespace
