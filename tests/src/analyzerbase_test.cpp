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

#include <algorithm>
#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <utility>
#include <vector>

#include <QColor>
#include <QCoreApplication>
#include <QHideEvent>
#include <QImage>
#include <QList>
#include <QPainter>
#include <QPalette>
#include <QRgb>
#include <QShowEvent>
#include <QSize>
#include <QString>
#include <QTest>
#include <QWidget>

#include "includes/shared_ptr.h"
#include "engine/enginebase.h"
#include "analyzer/fht.h"
#include "analyzer/blockanalyzer.h"
#include "analyzer/boomanalyzer.h"
#include "analyzer/waverubberanalyzer.h"
#include "analyzer/turbineanalyzer.h"
#include "analyzer/sonogramanalyzer.h"
#include "analyzer/nyancatanalyzer.h"

#include "devicepixels.h"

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

  // Keeps only the first samples, the rest is removed or silent.
  void KeepSamples(const size_t samples, const bool remove) {

    if (remove) {
      scope_.resize(samples);
    }
    else {
      std::fill(scope_.begin() + static_cast<Scope::difference_type>(samples), scope_.end(), static_cast<Scope::value_type>(0));
    }

  }

  // Sets the same level for all samples.
  void SetLevel(const int16_t level) { scope_.assign(4096, level); }

  // Sets interleaved stereo samples with one tone, with the frequency as a part of the highest frequency.
  void SetTone(const double frequency, const double amplitude = 3000.0) {

    scope_.resize(4096);
    for (size_t i = 0; i < scope_.size() / 2; ++i) {
      const int16_t sample = static_cast<int16_t>(std::sin(static_cast<double>(i) * M_PI * frequency) * amplitude);
      scope_[i * 2] = sample;
      scope_[(i * 2) + 1] = sample;
    }

  }

  const Scope &scope(const int chunk_length) override {
    Q_UNUSED(chunk_length)
    ++scope_count;
    return scope_;
  }

  int scope_count = 0;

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

  using Analyzer::IdleFrames;
  using Analyzer::interpolate;
  using Analyzer::ScaledColumnWidth;

  bool IsTimerActive() const { return Analyzer::timer_.isActive(); }
  bool WaitForTimerStopped() const { return QTest::qWaitFor([this]() { return !IsTimerActive(); }, 2000); }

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

// Regression test: the scope was also used when the analyzer was painted between the frames, like when the window is resized, which skipped samples, since the scope continues with the next samples each time.
template <typename Analyzer>
void CheckScopeIsOnlyUsedForNewFrames() {

  SharedPtr<TestEngine> engine = make_shared<TestEngine>();
  engine->SetSamples();

  ScopeRecordingAnalyzer<Analyzer> analyzer;
  analyzer.set_engine(engine);
  analyzer.resize(400, 80);
  analyzer.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));

  engine->SetState(EngineBase::State::Playing);
  analyzer.PaintFrame();
  EXPECT_EQ(1, engine->scope_count);
  const std::vector<float> frame_scope = analyzer.analyzed_scope;

  for (int i = 0; i < 5; ++i) {
    analyzer.repaint();
  }
  EXPECT_EQ(1, engine->scope_count);
  // The analyzer is still given the scope of the last frame.
  EXPECT_EQ(frame_scope, analyzer.analyzed_scope);

  analyzer.PaintFrame();
  EXPECT_EQ(2, engine->scope_count);
  EXPECT_EQ(frame_scope, analyzer.analyzed_scope);

}

// Regression test: with fewer samples than the analyzer uses, the rest was the already transformed values of the last frame, which were transformed again for each frame until they were infinite.
template <typename Analyzer>
void CheckMissingSamplesAreSilent() {

  SharedPtr<TestEngine> engine = make_shared<TestEngine>();
  engine->SetSamples();
  engine->SetState(EngineBase::State::Playing);

  ScopeRecordingAnalyzer<Analyzer> analyzer;
  analyzer.set_engine(engine);
  analyzer.resize(400, 80);
  analyzer.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));

  for (const size_t samples : { static_cast<size_t>(1022), static_cast<size_t>(318), static_cast<size_t>(0) }) {
    SCOPED_TRACE(testing::Message() << samples << " samples");
    engine->SetSamples();
    engine->KeepSamples(samples, false);
    analyzer.PaintFrame();
    const std::vector<float> silent_scope = analyzer.analyzed_scope;
    ASSERT_FALSE(silent_scope.empty());

    engine->SetSamples();
    analyzer.PaintFrame();
    engine->KeepSamples(samples, true);
    for (int i = 0; i < 50; ++i) {
      analyzer.PaintFrame();
      ASSERT_EQ(silent_scope, analyzer.analyzed_scope) << "Frame " << i;
    }
  }

}

// Resizes the analyzer and back, and returns what it shows, the whole rainbow is drawn again each time.
QImage ResizeAndBack(QWidget &widget, const int count) {

  const QSize size = widget.size();
  for (int i = 0; i < count; ++i) {
    widget.resize(size.width(), size.height() + 1);
    widget.repaint();
    widget.resize(size);
    widget.repaint();
  }

  return widget.grab().toImage();

}

// Regression test: the timer continued to draw new frames when paused and stopped, although nothing changed.
// Draws the frames until the analyzer is idle, checks that nothing changes after that, and that the timer is stopped until playback continues.
template <typename Analyzer>
void CheckTimerIsStoppedWhenIdle(const EngineBase::State state) {

  SharedPtr<TestEngine> engine = make_shared<TestEngine>();
  ScopeRecordingAnalyzer<Analyzer> analyzer;
  analyzer.set_engine(engine);
  analyzer.resize(400, 80);
  analyzer.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));

  // The bars are still falling when it's paused, since the last frame is silent.
  engine->SetSamples();
  engine->SetState(EngineBase::State::Playing);
  Q_EMIT engine->StateChanged(EngineBase::State::Playing);
  for (int i = 0; i < 10; ++i) {
    analyzer.PaintFrame();
  }
  engine->SetTone(0.0);
  analyzer.PaintFrame();
  EXPECT_TRUE(analyzer.IsTimerActive());

  engine->SetState(state);
  Q_EMIT engine->StateChanged(state);
  const int idle_frames = analyzer.IdleFrames(state);
  ASSERT_GT(idle_frames, 0);
  for (int i = 0; i < idle_frames; ++i) {
    EXPECT_TRUE(analyzer.IsTimerActive());
    analyzer.PaintFrame();
  }
  const QImage image = analyzer.grab().toImage();
  EXPECT_TRUE(analyzer.WaitForTimerStopped());
  for (int i = 0; i < 200; ++i) {
    analyzer.PaintFrame();
  }
  EXPECT_EQ(image, analyzer.grab().toImage());

  // A new frame is drawn when it's resized.
  analyzer.resize(410, 80);
  QCoreApplication::sendPostedEvents();
  EXPECT_TRUE(analyzer.IsTimerActive());
  for (int i = 0; i < analyzer.IdleFrames(state); ++i) {
    analyzer.PaintFrame();
  }
  EXPECT_TRUE(analyzer.WaitForTimerStopped());

  // The engine can report that it's playing before its state is playing, the timer isn't stopped again then.
  Q_EMIT engine->StateChanged(EngineBase::State::Playing);
  EXPECT_TRUE(analyzer.IsTimerActive());
  for (int i = 0; i < analyzer.IdleFrames(state); ++i) {
    analyzer.PaintFrame();
  }
  QTest::qWait(100);
  EXPECT_TRUE(analyzer.IsTimerActive());
  engine->SetState(EngineBase::State::Playing);
  const int scope_count = engine->scope_count;
  EXPECT_TRUE(QTest::qWaitFor([&engine, scope_count]() { return engine->scope_count > scope_count; }, 2000));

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

TEST(AnalyzerBaseTest, BlockAnalyzerScopeIsOnlyUsedForNewFrames) {
  CheckScopeIsOnlyUsedForNewFrames<BlockAnalyzer>();
}

TEST(AnalyzerBaseTest, NyanCatAnalyzerScopeIsOnlyUsedForNewFrames) {
  CheckScopeIsOnlyUsedForNewFrames<NyanCatAnalyzer>();
}

TEST(AnalyzerBaseTest, NyanCatAnalyzerMissingSamplesAreSilent) {
  CheckMissingSamplesAreSilent<NyanCatAnalyzer>();
}

TEST(AnalyzerBaseTest, BlockAnalyzerMissingSamplesAreSilent) {
  CheckMissingSamplesAreSilent<BlockAnalyzer>();
}

// Regression test: each time the analyzer was resized, the rainbow moved and the last frame was added again, so while paused, the rainbow was replaced with straight lines.
TEST(AnalyzerBaseTest, NyanCatAnalyzerRainbowKeptWhenResized) {

  SharedPtr<TestEngine> engine = make_shared<TestEngine>();
  ScopeRecordingAnalyzer<NyanCatAnalyzer> analyzer;
  analyzer.set_engine(engine);
  analyzer.resize(400, 80);
  analyzer.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));

  engine->SetState(EngineBase::State::Playing);
  for (int i = 0; i < 130; ++i) {
    engine->SetTone((i % 10) / 10.0);
    analyzer.PaintFrame();
  }

  engine->SetState(EngineBase::State::Paused);
  const QImage image = ResizeAndBack(analyzer, 1);
  EXPECT_EQ(image, ResizeAndBack(analyzer, 20));

  // The rainbow still moves with a new frame.
  engine->SetState(EngineBase::State::Playing);
  analyzer.PaintFrame();
  engine->SetState(EngineBase::State::Paused);
  EXPECT_NE(image, ResizeAndBack(analyzer, 1));

}

TEST(AnalyzerBaseTest, TimerIsStoppedWhenPaused) {

  CheckTimerIsStoppedWhenIdle<BlockAnalyzer>(EngineBase::State::Paused);
  CheckTimerIsStoppedWhenIdle<BoomAnalyzer>(EngineBase::State::Paused);
  CheckTimerIsStoppedWhenIdle<TurbineAnalyzer>(EngineBase::State::Paused);
  CheckTimerIsStoppedWhenIdle<SonogramAnalyzer>(EngineBase::State::Paused);
  CheckTimerIsStoppedWhenIdle<WaveRubberAnalyzer>(EngineBase::State::Paused);
  CheckTimerIsStoppedWhenIdle<NyanCatAnalyzer>(EngineBase::State::Paused);

}

TEST(AnalyzerBaseTest, TimerIsStoppedWhenStopped) {

  CheckTimerIsStoppedWhenIdle<SonogramAnalyzer>(EngineBase::State::Empty);
  CheckTimerIsStoppedWhenIdle<WaveRubberAnalyzer>(EngineBase::State::Empty);
  CheckTimerIsStoppedWhenIdle<NyanCatAnalyzer>(EngineBase::State::Empty);

}

// Regression test: the timer was started again when the state of the engine changed while the window was minimized, like for the next song.
TEST(AnalyzerBaseTest, TimerIsNotStartedWhileMinimized) {

  SharedPtr<TestEngine> engine = make_shared<TestEngine>();
  engine->SetState(EngineBase::State::Playing);
  ScopeRecordingAnalyzer<BlockAnalyzer> analyzer;
  analyzer.set_engine(engine);
  analyzer.resize(400, 80);
  analyzer.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));
  EXPECT_TRUE(analyzer.IsTimerActive());

  // Qt sends a hide event when the window is minimized, but the widget is still visible.
  QHideEvent hide_event;
  QCoreApplication::sendEvent(&analyzer, &hide_event);
  ASSERT_TRUE(analyzer.isVisible());
  EXPECT_FALSE(analyzer.IsTimerActive());

  Q_EMIT engine->StateChanged(EngineBase::State::Playing);
  EXPECT_FALSE(analyzer.IsTimerActive());
  analyzer.set_engine(engine);
  EXPECT_FALSE(analyzer.IsTimerActive());

  QShowEvent show_event;
  QCoreApplication::sendEvent(&analyzer, &show_event);
  EXPECT_TRUE(analyzer.IsTimerActive());

}

// The block, boom and turbine analyzers show an animation when stopped.
TEST(AnalyzerBaseTest, TimerIsNotStoppedDuringAnimationWhenStopped) {

  SharedPtr<TestEngine> engine = make_shared<TestEngine>();
  ScopeRecordingAnalyzer<BlockAnalyzer> block_analyzer;
  ScopeRecordingAnalyzer<BoomAnalyzer> boom_analyzer;
  ScopeRecordingAnalyzer<TurbineAnalyzer> turbine_analyzer;
  for (AnalyzerBase *analyzer : std::initializer_list<AnalyzerBase*>{ &block_analyzer, &boom_analyzer, &turbine_analyzer }) {
    analyzer->set_engine(engine);
    analyzer->resize(400, 80);
    analyzer->show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(analyzer));
  }
  for (int i = 0; i < 1000; ++i) {
    block_analyzer.PaintFrame();
    boom_analyzer.PaintFrame();
    turbine_analyzer.PaintFrame();
  }
  QTest::qWait(100);
  EXPECT_TRUE(block_analyzer.IsTimerActive());
  EXPECT_TRUE(boom_analyzer.IsTimerActive());
  EXPECT_TRUE(turbine_analyzer.IsTimerActive());

}

TEST(AnalyzerBaseTest, BlockAnalyzerPausedBeforePlayingShowsNothing) {
  CheckPausedBeforePlayingShowsNothing<BlockAnalyzer>();
}

// Regression test: values were skipped with fewer columns than values, so a narrow analyzer didn't show some tones.
TEST(AnalyzerBaseTest, InterpolateShowsAllValuesWithFewerColumns) {

  ScopeRecordingAnalyzer<BlockAnalyzer> analyzer;
  constexpr size_t kValues = 128;
  for (const size_t columns : { 32, 33, 65, 97, 127, 128 }) {
    for (size_t i = 0; i < kValues; ++i) {
      SCOPED_TRACE(testing::Message() << "Columns " << columns << " value " << i);
      std::vector<float> in_scope(kValues, 0.1F);
      in_scope[i] = 1.0F;
      std::vector<float> out_scope(columns);
      analyzer.interpolate(in_scope, out_scope);
      // Only the column which covers the value is high.
      const std::vector<float>::const_iterator highest = std::max_element(out_scope.cbegin(), out_scope.cend());
      ASSERT_FLOAT_EQ(1.0F, *highest);
      ASSERT_EQ(1, std::count(out_scope.cbegin(), out_scope.cend(), 1.0F));
      const double column = static_cast<double>(highest - out_scope.cbegin());
      ASSERT_NEAR(static_cast<double>(i * columns) / kValues, column, 1.0);
    }
  }

  // With more columns, the values between are interpolated.
  std::vector<float> out_scope(4);
  analyzer.interpolate({ 0.0F, 1.0F }, out_scope);
  EXPECT_EQ(std::vector<float>({ 0.0F, 0.5F, 1.0F, 1.0F }), out_scope);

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

// Regression test: the wave was removed when the analyzer was resized while paused.
TEST(AnalyzerBaseTest, WaveRubberAnalyzerWaveKeptWhenResizedWhilePaused) {

  SharedPtr<TestEngine> engine = make_shared<TestEngine>();
  engine->SetSamples();
  ScopeRecordingAnalyzer<WaveRubberAnalyzer> analyzer;
  analyzer.set_engine(engine);
  analyzer.resize(300, 80);
  analyzer.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));

  engine->SetState(EngineBase::State::Playing);
  analyzer.PaintFrame();
  const QImage image = analyzer.grab().toImage();
  engine->SetState(EngineBase::State::Paused);
  analyzer.PaintFrame();

  analyzer.resize(200, 60);
  analyzer.PaintFrame();
  EXPECT_NE(image, analyzer.grab().toImage());
  analyzer.resize(300, 80);
  analyzer.PaintFrame();
  EXPECT_EQ(image, analyzer.grab().toImage());

  // The wave of the last track isn't shown again when it's resized after playback was stopped.
  engine->SetState(EngineBase::State::Empty);
  analyzer.PaintFrame();
  const QImage stopped_image = analyzer.grab().toImage();
  EXPECT_NE(image, stopped_image);
  analyzer.resize(200, 60);
  analyzer.resize(300, 80);
  EXPECT_EQ(stopped_image, analyzer.grab().toImage());

}

// Regression test: the sonogram was removed, and the wave kept the old background color, when the palette changed while paused.
template <typename Analyzer>
void CheckPictureKeptWhenPaletteChanges() {

  SharedPtr<TestEngine> engine = make_shared<TestEngine>();
  engine->SetSamples();
  ScopeRecordingAnalyzer<Analyzer> analyzer;
  analyzer.set_engine(engine);
  analyzer.resize(200, 80);
  analyzer.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));

  engine->SetState(EngineBase::State::Playing);
  for (int i = 0; i < 100; ++i) {
    analyzer.PaintFrame();
  }
  engine->SetState(EngineBase::State::Paused);
  analyzer.PaintFrame();

  const QRgb window_color = analyzer.palette().color(QPalette::Window).rgb();
  const QImage image = analyzer.grab().toImage();

  QPalette palette = analyzer.palette();
  palette.setColor(QPalette::Window, QColor(0x20, 0x20, 0x40));
  analyzer.setPalette(palette);
  analyzer.PaintFrame();
  const QRgb new_window_color = palette.color(QPalette::Window).rgb();
  const QImage new_image = analyzer.grab().toImage();
  ASSERT_EQ(image.size(), new_image.size());

  int colored_pixels = 0;
  int different_pixels = 0;
  for (int y = 0; y < image.height(); ++y) {
    for (int x = 0; x < image.width(); ++x) {
      const QRgb color = image.pixel(x, y);
      if (color != window_color) ++colored_pixels;
      if (new_image.pixel(x, y) != (color == window_color ? new_window_color : color)) ++different_pixels;
    }
  }
  EXPECT_GT(colored_pixels, 100);
  EXPECT_LT(colored_pixels, image.width() * image.height());
  EXPECT_EQ(0, different_pixels);

  // The next frames have the new background color too.
  engine->SetState(EngineBase::State::Playing);
  analyzer.PaintFrame();
  const QImage next_image = analyzer.grab().toImage();
  for (int y = 0; y < next_image.height(); ++y) {
    for (int x = 0; x < next_image.width(); ++x) {
      ASSERT_NE(window_color, next_image.pixel(x, y));
    }
  }

}

TEST(AnalyzerBaseTest, SonogramAnalyzerKeptWhenPaletteChanges) {
  CheckPictureKeptWhenPaletteChanges<SonogramAnalyzer>();
}

TEST(AnalyzerBaseTest, WaveRubberAnalyzerWaveKeptWhenPaletteChanges) {
  CheckPictureKeptWhenPaletteChanges<WaveRubberAnalyzer>();
}

// Regression test: the animation when stopped moved one step each time the analyzer was painted, so it was faster with a higher framerate, and when it was painted between the frames.
TEST(AnalyzerBaseTest, StoppedAnimationTimeIsSameWithAllFramerates) {

  SharedPtr<TestEngine> engine = make_shared<TestEngine>();
  for (const int framerate : { 20, 25, 30, 60 }) {
    SCOPED_TRACE(framerate);
    ScopeRecordingAnalyzer<BlockAnalyzer> analyzer;
    analyzer.set_engine(engine);
    analyzer.ChangeTimeout(1000 / framerate);
    analyzer.resize(200, 80);
    analyzer.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));

    // The times in ms when the first wave starts and ends, and when the second wave starts.
    QList<int> times;
    bool wave_shown = false;
    for (int time = 0; time < 100000 && times.count() < 3; time += analyzer.timeout()) {
      analyzer.PaintFrame();
      const bool wave = *std::max_element(analyzer.analyzed_scope.cbegin(), analyzer.analyzed_scope.cend()) > 0.0F;
      if (wave != wave_shown) {
        wave_shown = wave;
        times << time;
      }
      analyzer.repaint();
    }
    ASSERT_EQ(3, times.count());
    EXPECT_NEAR(32000, times.at(0), 200);
    EXPECT_NEAR(8000, times.at(1) - times.at(0), 200);
    EXPECT_NEAR(40000, times.at(2) - times.at(0), 200);
  }

}

// Regression test: when the palette changed or the analyzer was resized while another window was active, the background got the color of inactive windows, and kept it when the window was activated.
template <typename Analyzer>
void CheckBackgroundHasColorOfActiveWindow() {

  const QColor active_color(250, 250, 250);
  const QColor inactive_color(200, 220, 200);

  SharedPtr<TestEngine> engine = make_shared<TestEngine>();
  engine->SetSamples();
  engine->SetState(EngineBase::State::Playing);
  ScopeRecordingAnalyzer<Analyzer> analyzer;
  analyzer.set_engine(engine);
  analyzer.resize(300, 60);
  analyzer.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));

  QWidget other_window;
  other_window.show();
  other_window.activateWindow();
  ASSERT_TRUE(QTest::qWaitForWindowActive(&other_window));
  ASSERT_FALSE(analyzer.isActiveWindow());

  QPalette palette = analyzer.palette();
  palette.setColor(QPalette::Active, QPalette::Window, active_color);
  palette.setColor(QPalette::Inactive, QPalette::Window, inactive_color);
  analyzer.setPalette(palette);

  for (const int width : { 300, 350 }) {
    SCOPED_TRACE(width);
    analyzer.resize(width, 60);
    for (int i = 0; i < 5; ++i) {
      analyzer.PaintFrame();
    }
    const QImage image = analyzer.grab().toImage();
    int active_pixels = 0;
    int inactive_pixels = 0;
    for (int y = 0; y < image.height(); ++y) {
      for (int x = 0; x < image.width(); ++x) {
        const QRgb color = image.pixel(x, y);
        // The block analyzer also has a darker color between the bars.
        if (color == active_color.rgb()) ++active_pixels;
        if (color == inactive_color.rgb() || color == inactive_color.darker(112).rgb()) ++inactive_pixels;
      }
    }
    EXPECT_GT(active_pixels, 1000);
    EXPECT_EQ(0, inactive_pixels);
  }

}

TEST(AnalyzerBaseTest, BlockAnalyzerBackgroundHasColorOfActiveWindow) {
  CheckBackgroundHasColorOfActiveWindow<BlockAnalyzer>();
}

TEST(AnalyzerBaseTest, SonogramAnalyzerBackgroundHasColorOfActiveWindow) {
  CheckBackgroundHasColorOfActiveWindow<SonogramAnalyzer>();
}

TEST(AnalyzerBaseTest, ScaledColumnsFillTheWidth) {

  using TestAnalyzer = ScopeRecordingAnalyzer<BlockAnalyzer>;
  EXPECT_EQ(4, TestAnalyzer::ScaledColumnWidth(100, 4, 256));
  EXPECT_EQ(4, TestAnalyzer::ScaledColumnWidth(1279, 4, 256));
  EXPECT_EQ(5, TestAnalyzer::ScaledColumnWidth(1280, 4, 256));
  EXPECT_EQ(5, TestAnalyzer::ScaledColumnWidth(1535, 4, 256));
  EXPECT_EQ(6, TestAnalyzer::ScaledColumnWidth(1536, 4, 256));
  for (int width = 160; width < 8000; ++width) {
    ASSERT_GE(256 * (TestAnalyzer::ScaledColumnWidth(width, 4, 256) + 1) - 1, width);
  }

}

// All frequencies are shown when scaled, also the highest, and the columns go to the right edge.
template <typename Analyzer>
void CheckScaledShowsAllFrequencies() {

  SharedPtr<TestEngine> engine = make_shared<TestEngine>();
  engine->SetState(EngineBase::State::Playing);
  for (const int width : { 1279, 1280, 1920, 2560, 3840 }) {
    ScopeRecordingAnalyzer<Analyzer> analyzer;
    analyzer.SetScaling(true);
    analyzer.set_engine(engine);
    analyzer.resize(width, 60);
    analyzer.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));
    ASSERT_EQ(width, analyzer.width());
    engine->SetTone(0.0, 0.0);
    for (int i = 0; i < 200; ++i) {
      analyzer.PaintFrame();
    }
    const QImage silent_image = analyzer.grab().toImage();

    for (const double frequency : { 0.1, 0.5, 0.98 }) {
      SCOPED_TRACE(testing::Message() << "Width " << width << " frequency " << frequency);
      engine->SetTone(0.0, 0.0);
      for (int i = 0; i < 200; ++i) {
        analyzer.PaintFrame();
      }
      engine->SetTone(frequency, 16000.0);
      analyzer.PaintFrame();
      EXPECT_EQ(256U, analyzer.analyzed_scope.size());
      const QImage image = analyzer.grab().toImage();
      int first_x = -1;
      int last_x = -1;
      for (int x = 0; x < image.width(); ++x) {
        for (int y = 0; y < image.height(); ++y) {
          if (image.pixel(x, y) == silent_image.pixel(x, y)) continue;
          if (first_x < 0) first_x = x;
          last_x = x;
        }
      }
      ASSERT_GE(first_x, 0);
      EXPECT_NEAR(frequency, (first_x + last_x) / 2.0 / image.width(), 0.02);
    }
  }

}

TEST(AnalyzerBaseTest, BlockAnalyzerScaledShowsAllFrequencies) {
  CheckScaledShowsAllFrequencies<BlockAnalyzer>();
}

TEST(AnalyzerBaseTest, BoomAnalyzerScaledShowsAllFrequencies) {
  CheckScaledShowsAllFrequencies<BoomAnalyzer>();
}

TEST(AnalyzerBaseTest, TurbineAnalyzerScaledShowsAllFrequencies) {
  CheckScaledShowsAllFrequencies<TurbineAnalyzer>();
}

// Regression test: the wave started in the middle instead of at the first sample, so there was a line from the middle to the first sample at the left edge.
TEST(AnalyzerBaseTest, WaveRubberAnalyzerWaveStartsAtFirstSample) {

  SharedPtr<TestEngine> engine = make_shared<TestEngine>();
  engine->SetState(EngineBase::State::Playing);
  ScopeRecordingAnalyzer<WaveRubberAnalyzer> analyzer;
  analyzer.set_engine(engine);
  analyzer.resize(1024, 81);
  analyzer.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));
  const QRgb window_color = analyzer.palette().color(QPalette::Window).rgb();

  for (const int level : { 30000, 0, -30000 }) {
    SCOPED_TRACE(level);
    engine->SetLevel(static_cast<int16_t>(level));
    analyzer.PaintFrame();

    // The wave is a flat line, also in the first column.
    const QImage image = analyzer.grab().toImage();
    const int device_pixel_ratio = static_cast<int>(analyzer.devicePixelRatioF());
    const int line_y = static_cast<int>(40.0 - (level / 32768.0 * 40.0));
    for (const int x : { 0, 1, 2, 500, 1000 }) {
      for (int y = 0; y < analyzer.height(); ++y) {
        EXPECT_EQ(y == line_y, image.pixel(x * device_pixel_ratio, y * device_pixel_ratio) != window_color) << "Column " << x << " row " << y;
      }
    }
  }

}

// Regression test: the wave only used half of the height with the highest level.
TEST(AnalyzerBaseTest, WaveRubberAnalyzerUsesWholeHeight) {

  for (const int height : { 36, 81 }) {
    SCOPED_TRACE(height);
    SharedPtr<TestEngine> engine = make_shared<TestEngine>();
    engine->SetTone(0.02, 32767.0);
    engine->SetState(EngineBase::State::Playing);
    ScopeRecordingAnalyzer<WaveRubberAnalyzer> analyzer;
    analyzer.set_engine(engine);
    analyzer.resize(400, height);
    analyzer.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));
    analyzer.PaintFrame();

    const QImage image = analyzer.grab().toImage();
    const QRgb window_color = analyzer.palette().color(QPalette::Window).rgb();
    int top = -1;
    int bottom = -1;
    for (int y = 0; y < image.height(); ++y) {
      for (int x = 0; x < image.width(); ++x) {
        if (image.pixel(x, y) != window_color) {
          if (top == -1) top = y;
          bottom = y;
        }
      }
    }
    EXPECT_LE(top, analyzer.devicePixelRatioF() * 2);
    EXPECT_GE(bottom, image.height() - 1 - (analyzer.devicePixelRatioF() * 2));

    // Silence is a line in the middle.
    engine->SetTone(0.0);
    analyzer.PaintFrame();
    const QImage silent_image = analyzer.grab().toImage();
    EXPECT_NE(window_color, silent_image.pixel(silent_image.width() / 2, static_cast<int>(((height - 1) / 2) * analyzer.devicePixelRatioF())));
  }

}

// Regression test: the new canvas wasn't initialized when the analyzer was resized, and it was drawn when the analyzer was painted before the next frame, so it flashed black, and kept showing it while paused until the next frame.
TEST(AnalyzerBaseTest, BlockAnalyzerResizedShowsBackground) {

  SharedPtr<TestEngine> engine = make_shared<TestEngine>();
  engine->SetState(EngineBase::State::Paused);

  BlockAnalyzer analyzer(nullptr);
  QPalette palette = analyzer.palette();
  palette.setColor(QPalette::Window, QColor(0x80, 0xa0, 0xc0));
  analyzer.setPalette(palette);
  analyzer.set_engine(engine);
  analyzer.resize(200, 80);
  analyzer.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));

  // The analyzer is painted right after the resize, before the next frame.
  analyzer.resize(300, 100);
  const QImage image = analyzer.grab().toImage();

  ASSERT_EQ(300, static_cast<int>(image.width() / image.devicePixelRatio()));
  const QRgb window_color = palette.color(QPalette::Window).rgb();
  const QRgb block_color = palette.color(QPalette::Window).darker(112).rgb();
  int background_pixels = 0;
  for (int y = 0; y < image.height(); ++y) {
    for (int x = 0; x < image.width(); ++x) {
      const QRgb pixel = image.pixel(x, y);
      if (pixel == window_color || pixel == block_color) ++background_pixels;
    }
  }
  EXPECT_EQ(image.width() * image.height(), background_pixels);

}

// The tests below are also run with QT_SCALE_FACTOR=2, to test drawing on high DPI screens, where the pixmaps of the analyzers have device pixels.
namespace {

// Returns the color of all device pixels of the device independent pixel, or an invalid color when they don't have the same color.
QColor PixelColor(const QImage &image, const qreal device_pixel_ratio, const int x, const int y) {

  const int device_x = static_cast<int>(x * device_pixel_ratio);
  const int device_y = static_cast<int>(y * device_pixel_ratio);
  const int size = std::max(1, static_cast<int>(device_pixel_ratio));
  const QColor color = image.pixelColor(device_x, device_y);
  for (int pixel_y = device_y; pixel_y < device_y + size; ++pixel_y) {
    for (int pixel_x = device_x; pixel_x < device_x + size; ++pixel_x) {
      if (image.pixelColor(pixel_x, pixel_y) != color) return QColor();
    }
  }

  return color;

}

// Shows the analyzer, and draws a frame with the samples of the engine.
template <typename Analyzer>
void ShowAndDrawFrame(ScopeRecordingAnalyzer<Analyzer> &analyzer, SharedPtr<TestEngine> engine) {

  engine->SetSamples();
  engine->SetState(EngineBase::State::Playing);
  analyzer.set_engine(engine);
  analyzer.resize(200, 80);
  analyzer.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));
  analyzer.PaintFrame();

}

// Draws the bars with the heights.
template <typename Analyzer>
class BarsAnalyzer : public Analyzer {
 public:
  BarsAnalyzer() : Analyzer(nullptr) {}

  static int ColumnWidth() { return Analyzer::kColumnWidth; }
  static void DrawPixelOutline(QPainter &p, const int x, const int y, const int outline_width, const int outline_height, const QColor &color) { Analyzer::DrawPixelOutline(p, x, y, outline_width, outline_height, color); }
  static void DrawPixelLine(QPainter &p, const int x1, const int x2, const int y, const QColor &color) { Analyzer::DrawPixelLine(p, x1, x2, y, color); }

  void DrawBars(const QList<double> &bar_heights) {

    for (qsizetype i = 0; i < bar_heights.size(); ++i) {
      Analyzer::bar_height_[static_cast<size_t>(i)] = bar_heights[i];
      Analyzer::peak_height_[static_cast<size_t>(i)] = 0;
    }
    Analyzer::DrawCanvas();

  }
};

// Returns the colors of the column from the first to the last row.
template <typename Analyzer>
QList<QColor> ColumnColors(const QImage &image, const qreal device_pixel_ratio, const int column, const int first_row, const int last_row) {

  QList<QColor> colors;
  const int x = column * (BarsAnalyzer<Analyzer>::ColumnWidth() + 1) + 2;
  for (int y = first_row; y <= last_row; ++y) {
    colors << PixelColor(image, device_pixel_ratio, x, y);
  }

  return colors;

}

// Draws two bars with different heights, the part of the bar pixmap is taken from the same rows, so the rows where both have a bar have the same colors.
template <typename Analyzer>
void CheckBarsHaveSameColorsInRows(const QList<double> &bar_heights, const int first_row, const int last_row) {

  SharedPtr<TestEngine> engine = make_shared<TestEngine>();
  engine->SetState(EngineBase::State::Paused);

  BarsAnalyzer<Analyzer> analyzer;
  analyzer.set_engine(engine);
  analyzer.resize(200, 80);
  analyzer.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));

  analyzer.DrawBars(bar_heights);
  const QImage image = analyzer.grab().toImage();
  const qreal device_pixel_ratio = analyzer.devicePixelRatioF();

  const QList<QColor> first_column_colors = ColumnColors<Analyzer>(image, device_pixel_ratio, 0, first_row, last_row);
  const QList<QColor> second_column_colors = ColumnColors<Analyzer>(image, device_pixel_ratio, 1, first_row, last_row);
  for (const QColor &color : first_column_colors) {
    EXPECT_TRUE(color.isValid());
    EXPECT_NE(analyzer.palette().color(QPalette::Window), color);
  }
  EXPECT_EQ(first_column_colors, second_column_colors);

}

}  // namespace

// Regression test: the pixmaps had device independent pixels, so the analyzers were scaled up and blurry on high DPI screens.
TEST(AnalyzerBaseTest, WaveRubberAnalyzerIsDrawnWithDevicePixels) {

  SharedPtr<TestEngine> engine = make_shared<TestEngine>();
  ScopeRecordingAnalyzer<WaveRubberAnalyzer> analyzer;
  ShowAndDrawFrame(analyzer, engine);
  const int device_pixel_ratio = WholeDevicePixelRatio(analyzer);
  if (device_pixel_ratio == 0) GTEST_SKIP() << "Needs a whole device pixel ratio above 1, like with QT_SCALE_FACTOR=2.";

  EXPECT_TRUE(HasDetailWithinPixels(analyzer.grab().toImage(), device_pixel_ratio));

}

TEST(AnalyzerBaseTest, RainbowAnalyzerIsDrawnWithDevicePixels) {

  SharedPtr<TestEngine> engine = make_shared<TestEngine>();
  ScopeRecordingAnalyzer<NyanCatAnalyzer> analyzer;
  ShowAndDrawFrame(analyzer, engine);
  const int device_pixel_ratio = WholeDevicePixelRatio(analyzer);
  if (device_pixel_ratio == 0) GTEST_SKIP() << "Needs a whole device pixel ratio above 1, like with QT_SCALE_FACTOR=2.";

  EXPECT_TRUE(HasDetailWithinPixels(analyzer.grab().toImage(), device_pixel_ratio));

}

// The parts of the pixmaps are taken with the source rectangle in device pixels.
TEST(AnalyzerBaseTest, BoomAnalyzerBarsAreDrawnWithDevicePixels) {
  // The height is 80, so the bars end at row 78, the first bar starts at row 60, the second at row 20.
  CheckBarsHaveSameColorsInRows<BoomAnalyzer>({ 20, 60 }, 62, 76);
}

TEST(AnalyzerBaseTest, TurbineAnalyzerBarsAreDrawnWithDevicePixels) {
  // The upper half of the bars ends at row 40, the first bar starts at row 30, the second at row 10.
  CheckBarsHaveSameColorsInRows<TurbineAnalyzer>({ 10, 30 }, 32, 38);
}

TEST(AnalyzerBaseTest, BlockAnalyzerBarsAreDrawnWithDevicePixels) {

  SharedPtr<TestEngine> engine = make_shared<TestEngine>();
  ScopeRecordingAnalyzer<BlockAnalyzer> analyzer;
  ShowAndDrawFrame(analyzer, engine);
  const QImage image = analyzer.grab().toImage();
  const qreal device_pixel_ratio = analyzer.devicePixelRatioF();

  // With the height 80, there are 27 rows of blocks which are 2 pixels high with 1 pixel between them, the last row starts at pixel 78.
  // Each bar is taken from the rows of the bar pixmap where it's drawn, so the last row of blocks has the same color for all bars, also when they have different heights.
  const QColor background_block_color = analyzer.palette().color(QPalette::Window).darker(112);
  QList<QColor> bar_colors;
  for (int column = 0; column < 40; ++column) {
    const QColor color = PixelColor(image, device_pixel_ratio, (column * 5) + 1, 78);
    EXPECT_TRUE(color.isValid());
    if (color != background_block_color && color != analyzer.palette().color(QPalette::Window)) {
      bar_colors << color;
    }
  }
  ASSERT_GE(bar_colors.size(), 2);
  for (const QColor &color : std::as_const(bar_colors)) {
    EXPECT_EQ(bar_colors.first(), color);
  }

}

TEST(AnalyzerBaseTest, SonogramAnalyzerScrollsWithDevicePixels) {

  SharedPtr<TestEngine> engine = make_shared<TestEngine>();
  ScopeRecordingAnalyzer<SonogramAnalyzer> analyzer;
  ShowAndDrawFrame(analyzer, engine);
  const qreal device_pixel_ratio = analyzer.devicePixelRatioF();
  const QImage first_image = analyzer.grab().toImage();

  // The next frame moves the last column one pixel to the left.
  analyzer.PaintFrame();
  const QImage second_image = analyzer.grab().toImage();

  int colored_rows = 0;
  for (int y = 1; y < analyzer.height(); ++y) {
    const QColor last_column_color = PixelColor(first_image, device_pixel_ratio, analyzer.width() - 1, y);
    EXPECT_TRUE(last_column_color.isValid());
    EXPECT_EQ(last_column_color, PixelColor(second_image, device_pixel_ratio, analyzer.width() - 2, y));
    if (last_column_color != analyzer.palette().color(QPalette::Window)) ++colored_rows;
  }
  EXPECT_GT(colored_rows, 0);

}

// Regression test: the sonogram was removed when the analyzer was resized.
TEST(AnalyzerBaseTest, SonogramAnalyzerKeptWhenResized) {

  SharedPtr<TestEngine> engine = make_shared<TestEngine>();
  ScopeRecordingAnalyzer<SonogramAnalyzer> analyzer;
  analyzer.set_engine(engine);
  analyzer.resize(200, 80);
  analyzer.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));

  // Fill the sonogram with different tones.
  engine->SetState(EngineBase::State::Playing);
  for (int i = 0; i < 200; ++i) {
    engine->SetTone(0.1 + ((i % 8) / 10.0));
    analyzer.PaintFrame();
  }
  engine->SetState(EngineBase::State::Paused);
  const QImage image = analyzer.grab().toImage();
  const int device_pixel_ratio = static_cast<int>(analyzer.devicePixelRatioF());
  const QRgb window_color = analyzer.palette().color(QPalette::Window).rgb();

  // The newest columns are kept at the right side, and the new part at the left side is empty.
  analyzer.resize(250, 80);
  const QImage wider_image = analyzer.grab().toImage();
  EXPECT_EQ(image, wider_image.copy(50 * device_pixel_ratio, 0, image.width(), image.height()));
  for (int y = 0; y < wider_image.height(); ++y) {
    ASSERT_EQ(window_color, wider_image.pixel((50 * device_pixel_ratio) - 1, y));
  }

  analyzer.resize(120, 80);
  const QImage narrower_image = analyzer.grab().toImage();
  EXPECT_EQ(image.copy(80 * device_pixel_ratio, 0, 120 * device_pixel_ratio, image.height()), narrower_image);

  // It's scaled to the new height.
  analyzer.resize(120, 160);
  const QImage higher_image = analyzer.grab().toImage();
  int different_pixels = 0;
  for (int y = 0; y < narrower_image.height(); ++y) {
    for (int x = 0; x < narrower_image.width(); ++x) {
      if (narrower_image.pixel(x, y) != higher_image.pixel(x, y * 2)) ++different_pixels;
    }
  }
  EXPECT_EQ(0, different_pixels);

}

// Regression test: each row showed one value of the spectrum from the lowest frequency, so high frequencies were only shown when the analyzer was at least 257 pixels high.
TEST(AnalyzerBaseTest, SonogramAnalyzerShowsAllFrequencies) {

  for (const int height : { 36, 80, 257, 400 }) {
    for (const double frequency : { 0.1, 0.5, 0.9 }) {
      SCOPED_TRACE(testing::Message() << "Height " << height << " frequency " << frequency);

      SharedPtr<TestEngine> engine = make_shared<TestEngine>();
      engine->SetTone(frequency);
      engine->SetState(EngineBase::State::Playing);
      ScopeRecordingAnalyzer<SonogramAnalyzer> analyzer;
      analyzer.set_engine(engine);
      analyzer.resize(200, height);
      analyzer.show();
      ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));
      analyzer.PaintFrame();

      const QImage image = analyzer.grab().toImage();
      const qreal device_pixel_ratio = analyzer.devicePixelRatioF();
      const int tone_y = height - 1 - static_cast<int>(frequency * (height - 1));
      // The tone can be at the edge between two rows.
      bool shown = false;
      for (int y = tone_y - 1; y <= tone_y + 1; ++y) {
        if (PixelColor(image, device_pixel_ratio, analyzer.width() - 1, y) != analyzer.palette().color(QPalette::Window)) shown = true;
      }
      EXPECT_TRUE(shown);
    }
  }

}

// The level of a tone is the same as without a window.
TEST(AnalyzerBaseTest, SpectrumShowsLevelOfTone) {

  constexpr int kSamples = 512;
  FHT fht(9);
  ASSERT_EQ(kSamples, fht.size());

  // A tone which matches one of the frequencies, and one between two.
  for (const double tone : { 40.0, 40.5 }) {
    SCOPED_TRACE(tone);
    std::vector<float> samples(kSamples);
    for (size_t i = 0; i < samples.size(); ++i) {
      samples[i] = static_cast<float>(std::sin(2.0 * M_PI * tone * static_cast<double>(i) / kSamples));
    }
    fht.spectrum(samples.data());
    const float highest = *std::max_element(samples.cbegin(), samples.cbegin() + (kSamples / 2));
    EXPECT_NEAR(highest, samples[40], 1.0);
    if (tone == 40.0) {
      EXPECT_NEAR(kSamples / 2.0, highest, 0.1);
    }
    else {
      EXPECT_GT(highest, kSamples / 2.0 * 0.8);
      EXPECT_LT(highest, kSamples / 2.0);
    }
    // The frequencies which are not next to the tone are at least 40 dB lower.
    for (int i = 0; i < kSamples / 2; ++i) {
      if (std::abs(i - tone) > 4.0) {
        ASSERT_LT(samples[static_cast<size_t>(i)], highest * 0.01) << "Frequency " << i;
      }
    }
  }

}

// Regression test: the samples were cut off without a window, so a tone between two of the frequencies was shown in many rows.
TEST(AnalyzerBaseTest, SonogramAnalyzerToneIsNotSpread) {

  SharedPtr<TestEngine> engine = make_shared<TestEngine>();
  engine->SetTone(40.5 / 256.0, 16000.0);
  engine->SetState(EngineBase::State::Playing);
  ScopeRecordingAnalyzer<SonogramAnalyzer> analyzer;
  analyzer.set_engine(engine);
  analyzer.resize(200, 257);
  analyzer.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));
  analyzer.PaintFrame();

  const QImage image = analyzer.grab().toImage();
  int colored_rows = 0;
  for (int y = 0; y < analyzer.height(); ++y) {
    if (PixelColor(image, analyzer.devicePixelRatioF(), analyzer.width() - 1, y) != analyzer.palette().color(QPalette::Window)) ++colored_rows;
  }
  EXPECT_GE(colored_rows, 2);
  EXPECT_LE(colored_rows, 12);

}

// Regression test: a tone was red from 5 % of the highest level, so louder tones all had the same color, and low levels were darker with a higher level.
TEST(AnalyzerBaseTest, SonogramAnalyzerColorShowsLevel) {

  int previous_hue = 360;
  for (const double level : { 0.004, 0.01, 0.03, 0.1, 0.25, 0.5, 1.0 }) {
    SCOPED_TRACE(level);
    SharedPtr<TestEngine> engine = make_shared<TestEngine>();
    // The frequency is one of the values of the spectrum.
    engine->SetTone(64.0 / 256.0, level * 32767.0);
    engine->SetState(EngineBase::State::Playing);
    ScopeRecordingAnalyzer<SonogramAnalyzer> analyzer;
    analyzer.set_engine(engine);
    analyzer.resize(200, 257);
    analyzer.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));
    analyzer.PaintFrame();

    const QImage image = analyzer.grab().toImage();
    const QColor color = PixelColor(image, analyzer.devicePixelRatioF(), analyzer.width() - 1, 256 - 64);
    ASSERT_NE(analyzer.palette().color(QPalette::Window), color);
    EXPECT_EQ(255, color.value());
    if (level > 0.4) {
      EXPECT_EQ(0, color.hue());
    }
    else {
      EXPECT_LT(color.hue(), previous_hue);
      EXPECT_GT(color.hue(), 0);
    }
    previous_hue = color.hue();
  }

  // Silence has the window color.
  EXPECT_EQ(QColor(Qt::blue), SonogramAnalyzer::LevelColor(0.0F, Qt::blue));

}

// The new column shows the whole spectrum from the bottom, each row has the highest value of its frequencies, the top row has the window color.
TEST(AnalyzerBaseTest, SonogramAnalyzerColumnShowsSpectrumWithDevicePixels) {

  SharedPtr<TestEngine> engine = make_shared<TestEngine>();
  ScopeRecordingAnalyzer<SonogramAnalyzer> analyzer;
  ShowAndDrawFrame(analyzer, engine);
  const qreal device_pixel_ratio = analyzer.devicePixelRatioF();
  const QImage image = analyzer.grab().toImage();
  const std::vector<float> &spectrum = analyzer.analyzed_scope;
  const QColor window_color = analyzer.palette().color(QPalette::Window);
  ASSERT_FALSE(spectrum.empty());

  EXPECT_EQ(window_color, PixelColor(image, device_pixel_ratio, analyzer.width() - 1, 0));

  int colored_rows = 0;
  for (int y = analyzer.height() - 1; y > 0; --y) {
    // The values which are shown in this row.
    const size_t row = static_cast<size_t>(analyzer.height() - 1 - y);
    const size_t rows = static_cast<size_t>(analyzer.height() - 1);
    float value = 0.0F;
    for (size_t i = row * spectrum.size() / rows; i < (row + 1) * spectrum.size() / rows; ++i) {
      value = std::max(value, spectrum[i]);
    }
    const QColor expected_color = SonogramAnalyzer::LevelColor(value, window_color);
    if (expected_color != window_color) ++colored_rows;
    EXPECT_EQ(expected_color.rgb(), PixelColor(image, device_pixel_ratio, analyzer.width() - 1, y).rgb()) << "Row " << y;
  }
  EXPECT_GT(colored_rows, 0);

}

// The outline and line are drawn with rectangles, which cover the same pixels as a pen of width 1 without scaling.
TEST(AnalyzerBaseTest, PixelOutlineAndLineCoverSamePixelsAsPen) {

  QImage pen_image(20, 20, QImage::Format_RGB32);
  pen_image.fill(Qt::black);
  {
    QPainter p(&pen_image);
    p.setPen(Qt::white);
    p.drawRect(2, 3, 5, 9);
    p.drawLine(1, 15, 12, 15);
  }

  QImage pixel_image(20, 20, QImage::Format_RGB32);
  pixel_image.fill(Qt::black);
  {
    QPainter p(&pixel_image);
    BarsAnalyzer<BoomAnalyzer>::DrawPixelOutline(p, 2, 3, 5, 9, Qt::white);
    BarsAnalyzer<BoomAnalyzer>::DrawPixelLine(p, 1, 12, 15, Qt::white);
  }

  EXPECT_EQ(pen_image, pixel_image);

}
