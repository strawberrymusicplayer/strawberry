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

#include <cmath>
#include <vector>

#include <QColor>
#include <QImage>
#include <QPainter>
#include <QPalette>
#include <QString>
#include <QTest>

#include "includes/shared_ptr.h"
#include "engine/enginebase.h"
#include "analyzer/blockanalyzer.h"
#include "analyzer/boomanalyzer.h"
#include "analyzer/waverubberanalyzer.h"

using std::make_shared;

namespace {

class TestEngine : public EngineBase {
 public:
  void SetState(const State state) { state_ = state; }

  // Sets interleaved stereo samples with a few frequencies, so the spectrum has values in all bands.
  void SetSamples() {

    scope_.resize(4096);
    for (size_t i = 0; i < scope_.size() / 2; ++i) {
      const double t = static_cast<double>(i);
      const double sample = (std::sin(t * 0.05) + std::sin(t * 0.4) + std::sin(t * 1.3) + std::sin(t * 2.5)) * 6000.0;
      scope_[i * 2] = static_cast<int16_t>(sample);
      scope_[(i * 2) + 1] = static_cast<int16_t>(sample);
    }

  }

  bool Init() override { return true; }
  State state() const override { return state_; }
  bool Play(const bool pause, const quint64 offset_nanosec) override {
    Q_UNUSED(pause)
    Q_UNUSED(offset_nanosec)
    return true;
  }
  void Stop(const bool stop_after = false) override { Q_UNUSED(stop_after) }
  void Pause() override {}
  void Unpause() override {}
  void Seek(const quint64 offset_nanosec) override { Q_UNUSED(offset_nanosec) }
  void SetVolumeSW(const uint percent) override { Q_UNUSED(percent) }
  void SetMuteSW(const bool mute) override { Q_UNUSED(mute) }
  qint64 position_nanosec() const override { return 0; }
  qint64 length_nanosec() const override { return 0; }
  OutputDetailsList GetOutputsList() const override { return OutputDetailsList(); }
  bool ValidOutput(const QString &output) override {
    Q_UNUSED(output)
    return true;
  }
  QString DefaultOutput() const override { return QString(); }
  bool CustomDeviceSupport(const QString &output) const override {
    Q_UNUSED(output)
    return false;
  }
  bool ALSADeviceSupport(const QString &output) const override {
    Q_UNUSED(output)
    return false;
  }
  bool ExclusiveModeSupport(const QString &output) const override {
    Q_UNUSED(output)
    return false;
  }
  bool FadingSupport(const QString &output) const override {
    Q_UNUSED(output)
    return false;
  }

 private:
  State state_ = State::Empty;
};

// Keeps the scope the analyzer was given to show.
template <typename Analyzer>
class ScopeRecordingAnalyzer : public Analyzer {
 public:
  ScopeRecordingAnalyzer() : Analyzer(nullptr) {}

  // Paints a new frame.
  void PaintFrame() {

    Analyzer::new_frame_ = true;
    Analyzer::repaint();

  }

  std::vector<float> analyzed_scope;

 protected:
  void analyze(QPainter &p, const std::vector<float> &scope, const bool new_frame) override {

    analyzed_scope = scope;
    Analyzer::analyze(p, scope, new_frame);

  }
};

// Regression test: the analyzer was given the samples together with the spectrum while paused, so the spectrum was squeezed to the left.
template <typename Analyzer>
void CheckPausedShowsLastSpectrum() {

  SharedPtr<TestEngine> engine = make_shared<TestEngine>();
  engine->SetSamples();

  ScopeRecordingAnalyzer<Analyzer> analyzer;
  analyzer.set_engine(engine);
  analyzer.resize(400, 80);
  analyzer.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));

  engine->SetState(EngineBase::State::Playing);
  analyzer.PaintFrame();
  const std::vector<float> playing_scope = analyzer.analyzed_scope;
  ASSERT_FALSE(playing_scope.empty());

  engine->SetState(EngineBase::State::Paused);
  analyzer.PaintFrame();
  EXPECT_EQ(playing_scope, analyzer.analyzed_scope);

  // Also when paused again later.
  analyzer.PaintFrame();
  EXPECT_EQ(playing_scope, analyzer.analyzed_scope);

}

// Paused before playing, there's nothing to show.
template <typename Analyzer>
void CheckPausedBeforePlayingShowsNothing() {

  SharedPtr<TestEngine> engine = make_shared<TestEngine>();
  engine->SetState(EngineBase::State::Paused);

  ScopeRecordingAnalyzer<Analyzer> analyzer;
  analyzer.set_engine(engine);
  analyzer.resize(400, 80);
  analyzer.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));

  analyzer.PaintFrame();
  ASSERT_FALSE(analyzer.analyzed_scope.empty());
  for (const float value : analyzer.analyzed_scope) {
    EXPECT_EQ(0.0F, value);
  }

}

}  // namespace

TEST(AnalyzerBaseTest, BlockAnalyzerPausedShowsLastSpectrum) {
  CheckPausedShowsLastSpectrum<BlockAnalyzer>();
}

TEST(AnalyzerBaseTest, BoomAnalyzerPausedShowsLastSpectrum) {
  CheckPausedShowsLastSpectrum<BoomAnalyzer>();
}

TEST(AnalyzerBaseTest, BlockAnalyzerPausedBeforePlayingShowsNothing) {
  CheckPausedBeforePlayingShowsNothing<BlockAnalyzer>();
}

// Regression test: the canvas was filled with another color when the analyzer was resized than for the frames, so while paused, the analyzer showed the wrong background color.
TEST(AnalyzerBaseTest, WaveRubberAnalyzerResizedWhilePausedHasWindowColor) {

  SharedPtr<TestEngine> engine = make_shared<TestEngine>();
  engine->SetState(EngineBase::State::Paused);

  WaveRubberAnalyzer analyzer(nullptr);
  QPalette palette = analyzer.palette();
  palette.setColor(QPalette::Window, QColor(0x20, 0x20, 0x40));
  palette.setColor(QPalette::AlternateBase, QColor(0xe0, 0xe0, 0xe0));
  analyzer.setPalette(palette);
  analyzer.set_engine(engine);
  analyzer.resize(200, 80);
  analyzer.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));

  analyzer.resize(300, 100);
  const QImage image = analyzer.grab().toImage();

  ASSERT_EQ(300, image.width());
  EXPECT_EQ(palette.color(QPalette::Window).rgb(), image.pixelColor(image.width() - 1, image.height() - 1).rgb());

}
