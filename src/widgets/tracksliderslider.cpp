/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>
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
#include <QSlider>
#include <QPoint>
#include <QCursor>
#include <QRect>
#include <QStyle>
#include <QStyleOption>
#include <QEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QEnterEvent>

#include "utilities/timeutils.h"
#include "constants/timeconstants.h"
#include "tracksliderpopup.h"
#include "tracksliderslider.h"

TrackSliderSlider::TrackSliderSlider(QWidget *parent)
    : QSlider(parent),
      popup_(new TrackSliderPopup(window())),
      mouse_hover_seconds_(0),
      wheel_accumulator_(0) {

  setMouseTracking(true);

  popup_->hide();
  QObject::connect(this, &TrackSliderSlider::valueChanged, this, &TrackSliderSlider::UpdateDeltaTime);
  QObject::connect(this, &TrackSliderSlider::rangeChanged, this, &TrackSliderSlider::RangeChanged);

}

void TrackSliderSlider::changeEvent(QEvent *e) {

  // When the slider is disabled mid-drag (stopping playback while seeking disables it via TrackSlider::SetStopped()), the mouse release is never delivered to it.
  // QAbstractSlider::changeEvent() clears the sliderDown state on disable, but not QSliderPrivate::pressedControl, which is what QSlider::mouseMoveEvent() drags by, so merely hovering would resume dragging once the slider is re-enabled.
  // Synthesize the release so the pressed state is fully cleared. This must happen before handing the event to QSlider, while sliderDown still reflects the drag.
  if (e->type() == QEvent::EnabledChange && !isEnabled() && isSliderDown()) {
    const QPoint global_pos = QCursor::pos();
    QMouseEvent mouse_event(QEvent::MouseButtonRelease, mapFromGlobal(global_pos), global_pos, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QSlider::mouseReleaseEvent(&mouse_event);
  }

  QSlider::changeEvent(e);

}

void TrackSliderSlider::mousePressEvent(QMouseEvent *e) {
  // QSlider asks QStyle which mouse button should do what (absolute move or page step).
  // We force our own behaviour here because it makes more sense for a music player IMO.

  Qt::MouseButton new_button = e->button();
  if (e->button() == Qt::LeftButton) {
    int abs_buttons = style()->styleHint(QStyle::SH_Slider_AbsoluteSetButtons);
    if (abs_buttons & Qt::LeftButton) {
      new_button = Qt::LeftButton;
    }
    else if (abs_buttons & Qt::MiddleButton) {
      new_button = Qt::MiddleButton;
    }
    else if (abs_buttons & Qt::RightButton) {
      new_button = Qt::RightButton;
    }
  }

  QMouseEvent new_event(e->type(), e->pos(), e->globalPosition(), new_button, new_button, e->modifiers());
  QSlider::mousePressEvent(&new_event);

  if (new_event.isAccepted()) {
    e->accept();
  }

}

void TrackSliderSlider::mouseReleaseEvent(QMouseEvent *e) {

  QSlider::mouseReleaseEvent(e);
  if (e->button() == Qt::XButton1) {
    Q_EMIT Previous();
  }
  else if (e->button() == Qt::XButton2) {
    Q_EMIT Next();
  }
  e->accept();

}

void TrackSliderSlider::mouseMoveEvent(QMouseEvent *e) {

  // Backstop against a stale pressed state from any path where the mouse release was lost (e.g. the slider was disabled or grabbed away mid-drag):
  // if no button is held, feed QSlider a release before the move, so a leftover pressedControl cannot turn hovering into dragging.
  // This is a no-op (early return in QSlider::mouseReleaseEvent()) when the state is clean.
  if (e->buttons() == Qt::NoButton) {
    QMouseEvent mouse_event(QEvent::MouseButtonRelease, e->position(), e->globalPosition(), Qt::LeftButton, Qt::NoButton, e->modifiers());
    QSlider::mouseReleaseEvent(&mouse_event);
  }

  QSlider::mouseMoveEvent(e);

  // Streams have no length, the popup would show 0:00, and the time elapsed as a negative time from there, the song can also change to a stream while hovering.
  if (maximum() <= minimum()) {
    if (popup_->isVisible()) popup_->hide();
    return;
  }

  // Borrowed from QSliderPrivate::pixelPosToRangeValue
  QStyleOptionSlider opt;
  initStyleOption(&opt);
  QRect gr = style()->subControlRect(QStyle::CC_Slider, &opt, QStyle::SC_SliderGroove, this);
  QRect sr = style()->subControlRect(QStyle::CC_Slider, &opt, QStyle::SC_SliderHandle, this);

  int slider_length = sr.width();
  int slider_min = gr.x();
  int slider_max = gr.right() - slider_length + 1;

  mouse_hover_seconds_ = QStyle::sliderValueFromPosition(minimum() / static_cast<int>(kMsecPerSec), maximum() / static_cast<int>(kMsecPerSec), e->pos().x() - slider_length / 2 - slider_min + 1, slider_max - slider_min);

  popup_->SetTexts(Utilities::PrettyTime(mouse_hover_seconds_), DeltaTimeText());

  // The popup is otherwise only shown when the mouse enters, it's hidden while there's no length, and the song can change from a stream while hovering.
  if (!popup_->isVisible() && isEnabled() && rect().contains(e->position().toPoint())) {
    popup_->show();
  }

  popup_->SetPopupPosition(mapTo(window(), QPoint(e->pos().x(), rect().center().y())));

}

void TrackSliderSlider::wheelEvent(QWheelEvent *e) {

  const int scroll_state = wheel_accumulator_ + e->angleDelta().y();
  const int steps = scroll_state / WHEEL_ROTATION_TO_SEEK;
  wheel_accumulator_ = scroll_state % WHEEL_ROTATION_TO_SEEK;

  if (steps < 0) {
    Q_EMIT SeekBackward();
  }
  else if (steps > 0) {
    Q_EMIT SeekForward();
  }
  e->accept();

}

void TrackSliderSlider::enterEvent(QEnterEvent *e) {

  QSlider::enterEvent(e);

  // Streams have no length, so there's no time to show.
  if (isEnabled() && maximum() > minimum()) {
    popup_->show();
  }

}

void TrackSliderSlider::leaveEvent(QEvent *e) {

  QSlider::leaveEvent(e);

  if (popup_->isVisible()) {
    popup_->hide();
  }

}

void TrackSliderSlider::RangeChanged(const int range_minimum, const int range_maximum) {

  // The song can change to a stream while the mouse is still over the slider, the popup would keep showing the time from the previous song.
  if (range_maximum <= range_minimum && popup_->isVisible()) {
    popup_->hide();
  }

}

void TrackSliderSlider::keyPressEvent(QKeyEvent *event) {

  if (event->key() == Qt::Key_Left || event->key() == Qt::Key_Down) {
    Q_EMIT SeekBackward();
    event->accept();
  }
  else if (event->key() == Qt::Key_Right || event->key() == Qt::Key_Up) {
    Q_EMIT SeekForward();
    event->accept();
  }
  else {
    QSlider::keyPressEvent(event);
  }

}

QString TrackSliderSlider::DeltaTimeText() const {

  const int delta_seconds = mouse_hover_seconds_ - (value() / static_cast<int>(kMsecPerSec));
  return Utilities::PrettyTimeDelta(delta_seconds);

}

void TrackSliderSlider::UpdateDeltaTime() {

  if (popup_->isVisible()) {
    popup_->SetSmallText(DeltaTimeText());
  }

}
