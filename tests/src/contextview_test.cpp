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

#include <QString>
#include <QUrl>
#include <QImage>
#include <QColor>
#include <QStackedWidget>
#include <QTest>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "collection/collectionview.h"
#include "covermanager/albumcoverchoicecontroller.h"
#include "lyrics/lyricsproviders.h"
#include "context/contextview.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

class ContextViewTest : public ::testing::Test {
 protected:
  void SetUp() override {
    context_view_.Init(&collectionview_, &album_cover_choice_controller_, SharedPtr<Player>(), make_shared<LyricsProviders>());
    widget_stacked_ = context_view_.findChild<QStackedWidget*>();
  }

  CollectionView collectionview_;
  AlbumCoverChoiceController album_cover_choice_controller_;
  ContextView context_view_;
  QStackedWidget *widget_stacked_ = nullptr;
};

Song SongWithUrl(const QString &url) {

  Song song(Song::Source::LocalFile);
  song.set_url(QUrl(url));
  song.set_valid(true);
  return song;

}

QImage Cover() {

  QImage image(100, 100, QImage::Format_RGB32);
  image.fill(QColor(Qt::red));
  return image;

}

// Regression test: when a song started while fading to the stopped cover, and its cover was not loaded yet, the stopped view was shown when the fade finished.
TEST_F(ContextViewTest, SongStartedWhileFadingToStoppedIsStillShown) {

  ASSERT_NE(nullptr, widget_stacked_);
  QWidget *widget_stop = widget_stacked_->widget(0);
  QWidget *widget_play = widget_stacked_->widget(1);

  const Song first_song = SongWithUrl(u"file:///first.flac"_s);
  context_view_.SongChanged(first_song);
  context_view_.AlbumCoverLoaded(first_song, Cover());
  ASSERT_EQ(widget_play, widget_stacked_->currentWidget());

  // Stopping fades to the stopped cover, and the next song starts before the fade finished.
  context_view_.Stopped();
  context_view_.SongChanged(SongWithUrl(u"file:///second.flac"_s));
  ASSERT_EQ(widget_play, widget_stacked_->currentWidget());

  // The fade takes a second.
  QTest::qWait(1500);
  EXPECT_EQ(widget_play, widget_stacked_->currentWidget());
  EXPECT_NE(widget_stop, widget_stacked_->currentWidget());

}

// The stopped view is still shown when the fade to the stopped cover finishes without a song playing.
TEST_F(ContextViewTest, StoppedIsShownWhenFadeFinishes) {

  ASSERT_NE(nullptr, widget_stacked_);
  QWidget *widget_stop = widget_stacked_->widget(0);

  const Song song = SongWithUrl(u"file:///first.flac"_s);
  context_view_.SongChanged(song);
  context_view_.AlbumCoverLoaded(song, Cover());

  context_view_.Stopped();
  EXPECT_TRUE(QTest::qWaitFor([this, widget_stop]() { return widget_stacked_->currentWidget() == widget_stop; }, 5000));

}

}  // namespace
