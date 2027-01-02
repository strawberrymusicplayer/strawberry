/*
 * Strawberry Music Player
 * Copyright 2026, Strawberry contributors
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

#include <algorithm>

#include <QtGlobal>
#include <QProxyStyle>
#include <QPixmap>
#include <QPainter>
#include <QPen>
#include <QPoint>
#include <QColor>
#include <QSize>
#include <QSizePolicy>
#include <QSlider>
#include <QStyleOption>
#include <QStyleOptionComplex>
#include <QStyleOptionSlider>
#include <QTimeLine>
#include <QStyle>
#include <QEvent>

#include "settings/settings.h"
#include "constants/waveformsettings.h"
#include "utilities/colorutils.h"
#include "waveform/waveformrenderer.h"
#include "waveformproxystyle.h"

namespace {
// Width of the playhead cursor line (D-06: thin vertical line, no arrow handle).
constexpr int kCursorWidth = 1;
// Alpha applied to the Highlight color for the played region: same hue, dimmed.
constexpr float kPlayedAlpha = 0.55F;
// Duration of the waveform fade-in / fade-out transition in milliseconds.
constexpr int kFadeDurationMs = 1000;
}  // namespace

WaveformProxyStyle::WaveformProxyStyle(QSlider *slider, QObject *parent)
    : QProxyStyle(nullptr),
      slider_(slider),
      show_(false),
      color_(),
      use_album_cover_color_(false),
      state_(State::WaveformOff),
      fade_timeline_(new QTimeLine(kFadeDurationMs, this)),
      waveform_pixmap_dirty_(true) {

  Q_UNUSED(parent)

  slider->setStyle(this);
  slider->installEventFilter(this);

  QObject::connect(fade_timeline_, &QTimeLine::valueChanged, this, &WaveformProxyStyle::FaderValueChanged);

  // The waveform is not shown until it's enabled, so the slider starts at the size of the normal slider.
  slider_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

  ReloadSettings();

}

void WaveformProxyStyle::ReloadSettings() {

  // Whether the waveform is shown on the seekbar is controlled by TrackSlider via
  // SetShowWaveform (driven by the persisted SeekbarSettings::Mode), not read here.
  Settings s;
  s.beginGroup(WaveformSettings::kSettingsGroup);
  color_ = s.value(WaveformSettings::kColor).value<QColor>();
  use_album_cover_color_ = s.value(WaveformSettings::kAlbumCoverColor, false).toBool();
  s.endGroup();

  // A color change requires a fresh render of the bar pixmaps.
  waveform_pixmap_dirty_ = true;

  NextState();

}

void WaveformProxyStyle::SetAlbumCoverColor(const QColor &color) {

  if (color == album_cover_color_) return;

  album_cover_color_ = color;
  if (!use_album_cover_color_) return;

  waveform_pixmap_dirty_ = true;
  // Without waveform data, the waveform fading out is kept, it can't be drawn again.
  if (!data_.isEmpty()) {
    fade_target_ = QPixmap();
  }
  slider_->update();

}

// An empty byte array means there's no waveform, so just show a normal slider.
void WaveformProxyStyle::SetWaveformData(const QByteArray &data) {

  data_ = data;
  waveform_pixmap_dirty_ = true;  // Redraw next time

  // The fade target is the waveform of the previous data, when the data changes while fading, like on a quick track change, the fade would continue with the previous waveform, and then jump to the new one.
  fade_target_ = QPixmap();

  NextState();
  slider_->update();

}

// If the waveform is disabled then a normal slider will always be shown.
// Emits WaveformShow when the state changes so TrackSlider can enforce mutual exclusivity against the moodbar, keeping the same mainwindow:954 connection.
void WaveformProxyStyle::SetShowWaveform(const bool show) {

  if (show == show_) return;

  show_ = show;

  // The slider shows the normal slider, or the moodbar which sets the size when it's shown after this.
  if (!show_) {
    slider_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    slider_->updateGeometry();
  }

  NextState();

  // Notify the controller so it starts or stops generating the current song's waveform for the seekbar.
  Q_EMIT WaveformShow(show);

}

void WaveformProxyStyle::NextState() {

  const bool visible = show_ && !data_.isEmpty();

  // While the regular slider should stay at the standard size (Fixed), the waveform should use all available space (MinimumExpanding) so it expands vertically when active (REN-03).
  // The moodbar is on the same slider, so only set the size when the waveform is the seekbar mode, otherwise reloading the settings or new waveform data would shrink the moodbar.
  if (show_) {
    slider_->setSizePolicy(QSizePolicy::Expanding, visible ? QSizePolicy::MinimumExpanding : QSizePolicy::Fixed);
    slider_->updateGeometry();
  }

  if ((visible && (state_ == State::WaveformOn || state_ == State::FadingToOn)) || (!visible && (state_ == State::WaveformOff || state_ == State::FadingToOff))) {
    return;
  }

  const QTimeLine::Direction direction = visible ? QTimeLine::Direction::Forward : QTimeLine::Direction::Backward;

  if (state_ == State::WaveformOn || state_ == State::WaveformOff) {
    // Start the fade from the beginning.
    fade_timeline_->setDirection(direction);
    if (fade_timeline_->state() != QTimeLine::State::NotRunning) {
      fade_timeline_->stop();
    }
    fade_timeline_->start();

    fade_source_ = QPixmap();
    fade_target_ = QPixmap();
  }
  else {
    // Stop an existing fade and start fading the other direction from the same place.
    fade_timeline_->stop();
    fade_timeline_->setDirection(direction);
    fade_timeline_->resume();
  }

  state_ = visible ? State::FadingToOn : State::FadingToOff;

}

void WaveformProxyStyle::FaderValueChanged(const qreal value) {
  Q_UNUSED(value);
  slider_->update();
}

bool WaveformProxyStyle::eventFilter(QObject *object, QEvent *event) {

  if (object == slider_) {
    switch (event->type()) {
      case QEvent::Resize:
        // The widget was resized, we've got to render a new pixmap.
        waveform_pixmap_dirty_ = true;
        break;

      case QEvent::PaletteChange:
        // The palette was changed, we've got to render a new pixmap.
        waveform_pixmap_dirty_ = true;
        // The pixmaps of a fade are drawn again with the new palette, the normal slider always, the waveform when there's waveform data to draw it.
        // Without waveform data, the waveform fading out is kept, it can't be drawn again.
        fade_source_ = QPixmap();
        if (!data_.isEmpty()) {
          fade_target_ = QPixmap();
        }
        break;

      default:
        break;
    }
  }

  return QProxyStyle::eventFilter(object, event);

}

void WaveformProxyStyle::drawComplexControl(ComplexControl control, const QStyleOptionComplex *option, QPainter *painter, const QWidget *widget) const {

  const QStyleOptionSlider *slider_option = qstyleoption_cast<const QStyleOptionSlider*>(option);

  if (control != CC_Slider || widget != slider_ || !slider_option) {
    QProxyStyle::drawComplexControl(control, option, painter, widget);
    return;
  }

  // const_cast is required because Render must update mutable state (the dirty flag, the pixmap cache and the fade state machine).
  const_cast<WaveformProxyStyle*>(this)->Render(control, slider_option, painter, widget);

}

void WaveformProxyStyle::Render(const ComplexControl control, const QStyleOptionSlider *option, QPainter *painter, const QWidget *widget) {

  const qreal fade_value = fade_timeline_->currentValue();

  // Have we finished fading?
  if (state_ == State::FadingToOn && fade_value == 1.0) {
    state_ = State::WaveformOn;
    fade_source_ = QPixmap();
    fade_target_ = QPixmap();
  }
  else if (state_ == State::FadingToOff && fade_value == 0.0) {
    state_ = State::WaveformOff;
    fade_source_ = QPixmap();
    fade_target_ = QPixmap();
  }

  // Live split-pixel computation (D-06/D-07): drives both the played/unplayed color boundary and the cursor overdraw.
  // Recomputed every repaint so it tracks playback while the cached bar pixmaps stay position-independent.
  int x_split = 0;
  if (option->maximum > option->minimum) {
    const qint64 delta = static_cast<qint64>(option->sliderValue) - static_cast<qint64>(option->minimum);
    const qint64 range = static_cast<qint64>(option->maximum) - static_cast<qint64>(option->minimum);
    x_split = static_cast<int>(delta * static_cast<qint64>(option->rect.width()) / range);
    // sliderValue is not guaranteed to be within [minimum, maximum] (TrackSlider::SetValue sets the maximum then the value, briefly leaving sliderValue > maximum), which would otherwise yield a negative-width unplayed clip rect and a cursor past the groove edge.
    x_split = std::clamp(x_split, 0, option->rect.width());
  }

  // Use the slider's palette consistently for every paint path so the fade source, the rendered bars and the cursor all share the same colors and no seam appears during the crossfade.
  const QPalette palette = slider_->palette();
  const QColor cursor_color = palette.color(QPalette::Active, QPalette::WindowText);

  switch (state_) {
    case State::FadingToOn:
    case State::FadingToOff:
      // Update the cached pixmaps if necessary.
      if (fade_source_.isNull()) {
        // Draw the normal slider into the fade source pixmap.
        fade_source_ = QPixmap(option->rect.size());
        fade_source_.fill(palette.color(QPalette::Active, QPalette::Window));

        QPainter p(&fade_source_);
        QStyleOptionSlider opt_copy(*option);
        opt_copy.rect.moveTo(0, 0);

        QProxyStyle::drawComplexControl(control, &opt_copy, &p, widget);

        p.end();
      }

      if (fade_target_.isNull()) {
        // The waveform fading out is drawn again too when there's data for it, like after a palette change.
        if (!data_.isEmpty()) {
          EnsureWaveformRendered();
        }
        // Fade towards the unplayed bars; the split need not animate during the crossfade (the live composite takes over once the fade completes).
        fade_target_ = waveform_pixmap_unplayed_;
      }

      // Blend the pixmaps into each other.
      painter->drawPixmap(option->rect, fade_source_);
      painter->setOpacity(fade_value);
      painter->drawPixmap(option->rect, fade_target_);
      painter->setOpacity(1.0);
      break;

    case State::WaveformOff:
      // It's a normal slider widget.
      QProxyStyle::drawComplexControl(control, option, painter, widget);
      break;

    case State::WaveformOn: {
      EnsureWaveformRendered();

      // Composite the two position-independent pixmaps around the live split: played bars left of x_split, unplayed bars at/right of it.
      // The QSlider repaints its groove on every value change, so this tracks playback.
      const QRect played_rect(option->rect.left(), option->rect.top(), x_split, option->rect.height());
      const QRect unplayed_rect(option->rect.left() + x_split, option->rect.top(), option->rect.width() - x_split, option->rect.height());

      painter->save();
      painter->setClipRect(played_rect);
      painter->drawPixmap(option->rect, waveform_pixmap_played_);
      painter->restore();

      painter->save();
      painter->setClipRect(unplayed_rect);
      painter->drawPixmap(option->rect, waveform_pixmap_unplayed_);
      painter->restore();

      // Overlay the cursor line at the split.
      painter->setPen(QPen(cursor_color, kCursorWidth));
      painter->drawLine(option->rect.left() + x_split, option->rect.top(), option->rect.left() + x_split, option->rect.bottom());
      break;
    }
  }

}

void WaveformProxyStyle::EnsureWaveformRendered() {

  if (!waveform_pixmap_dirty_) return;

  // Render at the device-pixel-ratio-scaled size so the waveform stays sharp on HiDPI displays, then tag each pixmap with the ratio so it draws back at the device-independent geometry.
  const qreal dpr = slider_->devicePixelRatioF();
  const QSize dpr_size = slider_->size() * dpr;
  const QPalette palette = slider_->palette();

  // Use the user's custom color when set; fall back to the theme Highlight so the default look follows the current theme without any explicit preference.
  QColor unplayed_color = color_.isValid() ? color_ : palette.color(QPalette::Active, QPalette::Highlight);
  if (use_album_cover_color_ && album_cover_color_.isValid()) {
    unplayed_color = Utilities::ColorWithContrast(album_cover_color_, palette.color(QPalette::Active, QPalette::Window), 3.0F);
  }
  QColor played_color = unplayed_color;
  played_color.setAlphaF(kPlayedAlpha);

  QPixmap unplayed = WaveformRenderer::RenderToPixmap(data_, dpr_size, palette, unplayed_color);
  unplayed.setDevicePixelRatio(dpr);
  waveform_pixmap_unplayed_ = unplayed;

  QPixmap played = WaveformRenderer::RenderToPixmap(data_, dpr_size, palette, played_color);
  played.setDevicePixelRatio(dpr);
  waveform_pixmap_played_ = played;

  waveform_pixmap_dirty_ = false;

}

QRect WaveformProxyStyle::subControlRect(ComplexControl cc, const QStyleOptionComplex *opt, SubControl sc, const QWidget *widget) const {

  if (cc != QStyle::CC_Slider || widget != slider_) {
    return QProxyStyle::subControlRect(cc, opt, sc, widget);
  }

  switch (state_) {
    case State::WaveformOff:
    case State::FadingToOff:
      break;

    case State::WaveformOn:
    case State::FadingToOn:
      switch (sc) {
        case SC_SliderGroove:
          return opt->rect.adjusted(kWaveformMarginSize, kWaveformMarginSize, -kWaveformMarginSize, -kWaveformMarginSize);

        case SC_SliderHandle:{
          const QStyleOptionSlider *slider_opt = qstyleoption_cast<const QStyleOptionSlider*>(opt);
          if (!slider_opt) break;

          int x_offset = 0;

          // slider_opt->{maximum,minimum} can have the value 0 (their default values), so this check avoids a division by 0.
          if (slider_opt->maximum > slider_opt->minimum) {
            const qint64 slider_delta = static_cast<qint64>(slider_opt->sliderValue) - static_cast<qint64>(slider_opt->minimum);
            const qint64 slider_range = static_cast<qint64>(slider_opt->maximum) - static_cast<qint64>(slider_opt->minimum);
            // No arrow width subtracted: the waveform uses a thin line cursor (D-06).
            const qint64 x = slider_delta * static_cast<qint64>(opt->rect.width()) / slider_range;
            // Clamp to the groove width so a transient sliderValue > maximum cannot place the cursor handle outside the groove (see CR-02 in the Render path).
            x_offset = std::clamp(static_cast<int>(x), 0, opt->rect.width());
          }

          return QRect(QPoint(opt->rect.left() + x_offset, opt->rect.top()), QSize(kCursorWidth, opt->rect.height()));
        }

        default:
          break;
      }
  }

  return QProxyStyle::subControlRect(cc, opt, sc, widget);

}

