/***************************************************************************
                        volumeslider.cpp
                        -------------------
   begin                : Dec 15 2003
   copyright            : (C) 2003 by Mark Kretschmann
   email                : markey@web.de
   copyright            : (C) 2005 by Gábor Lehel
   email                : illissius@gmail.com
   copyright            : (C) 2018-2026 by Jonas Kvinge
   email                : jonas@jkvinge.net
***************************************************************************/

/***************************************************************************
*                                                                         *
*   This program is free software; you can redistribute it and/or modify  *
*   it under the terms of the GNU General Public License as published by  *
*   the Free Software Foundation; either version 2 of the License, or     *
*   (at your option) any later version.                                   *
*                                                                         *
***************************************************************************/

#include <algorithm>

#include <QSlider>
#include <QHash>
#include <QString>
#include <QImage>
#include <QPixmap>
#include <QPalette>
#include <QPainter>
#include <QFont>
#include <QBrush>
#include <QPen>
#include <QPoint>
#include <QPolygon>
#include <QRect>
#include <QSize>
#include <QMenu>
#include <QStyle>
#include <QStyleOption>
#include <QTimer>
#include <QAction>
#include <QLinearGradient>
#include <QEnterEvent>
#include <QPaintEvent>
#include <QContextMenuEvent>
#include <QMouseEvent>
#include <QWheelEvent>

#include "volumeslider.h"

using namespace Qt::Literals::StringLiterals;

namespace {
// The native size of the volumeslider-gradient.png artwork, and the position of the volume track in it.
// The artwork is scaled to the widget width when it's drawn.
constexpr int kArtworkWidth = 112;
constexpr int kArtworkHeight = 36;
constexpr int kArtworkTrackLeft = 6;
constexpr int kArtworkTrackRight = 104;
}  // namespace

VolumeSlider::VolumeSlider(QWidget *parent, const uint max)
    : SliderSlider(Qt::Horizontal, parent, static_cast<int>(max)),
      wheel_accumulator_(0),
      muted_(false),
      anim_enter_(false),
      anim_count_(0),
      timer_anim_(new QTimer(this)),
      pixmap_inset_(drawVolumePixmap(kArtworkWidth)),
      gradient_mask_(u":/pictures/volumeslider-gradient.png"_s) {

  setFocusPolicy(Qt::NoFocus);

  // Store theme colors to check which pixmaps are drawn again when the palette changes.
  previous_theme_text_color_ = palette().color(QPalette::WindowText);
  previous_theme_highlight_color_ = palette().color(QPalette::Highlight);

  UpdateVolumeFont();

  drawVolumeSliderHandle();
  generateGradient(kArtworkWidth);

  setMinimumWidth(kArtworkWidth);
  setMinimumHeight(kArtworkHeight);

  QObject::connect(timer_anim_, &QTimer::timeout, this, &VolumeSlider::slotAnimTimer);

}

void VolumeSlider::SetEnabled(const bool enabled) {
  QSlider::setEnabled(enabled);
  QSlider::setVisible(enabled);
}

void VolumeSlider::SetMuted(const bool muted) {

  if (muted == muted_) return;
  muted_ = muted;
  update();

}

void VolumeSlider::HandleWheel(const int delta) {

  const int scroll_state = wheel_accumulator_ + delta;
  const int steps = scroll_state / WHEEL_ROTATION_PER_STEP;
  wheel_accumulator_ = scroll_state % WHEEL_ROTATION_PER_STEP;

  if (steps != 0) {
    wheeling_ = true;

    QSlider::setValue(SliderSlider::value() + steps);
    Q_EMIT SliderReleased(value());

    wheeling_ = false;
  }

}

void VolumeSlider::paintEvent(QPaintEvent *e) {

  Q_UNUSED(e)

  QPainter p(this);

  // The gradient and inset pixmaps are generated at the widget width, so the fill and the handle reach the end of the track at 100% volume with any widget width.
  // The artwork has a fixed native size of 112x36.

  // The pixmaps have device pixels, so they are drawn again when the device pixel ratio changed, like when the window was moved to another screen.
  const qreal device_pixel_ratio = devicePixelRatioF();

  // The pixmaps are drawn again with new theme colors in changeEvent(), here only for a new width or device pixel ratio.
  if (qRound(pixmap_inset_.deviceIndependentSize().width()) != width() || !qFuzzyCompare(pixmap_inset_.devicePixelRatio(), device_pixel_ratio)) {
    pixmap_inset_ = drawVolumePixmap(width());
  }
  if (qRound(pixmap_gradient_.deviceIndependentSize().width()) != width() || !qFuzzyCompare(pixmap_gradient_.devicePixelRatio(), device_pixel_ratio)) {
    generateGradient(width());
  }

  // The fill and the handle both end at the same position in the track.
  const int track_left = trackLeft();
  const int offset = track_left + static_cast<int>(static_cast<double>((trackRight() - track_left) * value()) / std::max(1, maximum()));

  // The width of the part of the gradient is in device pixels of the pixmap.
  p.drawPixmap(0, 0, pixmap_gradient_, 0, 0, qRound(offset * pixmap_gradient_.devicePixelRatio()), 0);
  p.drawPixmap(0, 0, pixmap_inset_);
  // The handle is kept inside the widget, since it's wider than the space before and after the track, so it would be clipped at 0% and 100%.
  const int handle_width = handle_pixmaps_.value(0).width();
  p.drawPixmap(std::clamp(offset - handle_width / 2, 0, std::max(0, width() - handle_width)), 0, handle_pixmaps_[anim_count_]);

  // Draw percentage number, or "Muted" in its place when muted
  p.setPen(palette().color(QPalette::Normal, QPalette::Text));
  p.setFont(volume_font_);

  const QString text = muted_ ? tr("Muted") : QString::number(value()) + QLatin1Char('%');
  const QRect rect(0, 0, 34, 15);
  p.drawText(rect, Qt::AlignRight | Qt::AlignVCenter, text);

}

// The start and the end of the volume track in the widget, the artwork is scaled to the widget width.
int VolumeSlider::trackLeft() const {

  return qRound(static_cast<double>(kArtworkTrackLeft * width()) / kArtworkWidth);

}

int VolumeSlider::trackRight() const {

  return qRound(static_cast<double>(kArtworkTrackRight * width()) / kArtworkWidth);

}

void VolumeSlider::generateGradient(const int pixmap_width) {

  // Scale the fixed-size mask to the widget width in device pixels, so the gradient fill covers the whole slider, and is sharp on high DPI screens.
  const qreal device_pixel_ratio = devicePixelRatioF();
  const QSize device_size(qRound((pixmap_width > 0 ? pixmap_width : gradient_mask_.width()) * device_pixel_ratio), qRound(gradient_mask_.height() * device_pixel_ratio));
  const QImage scaled_mask = device_size != gradient_mask_.size() ? gradient_mask_.scaled(device_size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation) : gradient_mask_;

  QImage gradient_image(scaled_mask.size(), QImage::Format_ARGB32_Premultiplied);
  QPainter p(&gradient_image);

  QLinearGradient gradient(gradient_image.rect().topLeft(), gradient_image.rect().topRight());
  gradient.setColorAt(0, palette().color(QPalette::Window));
  gradient.setColorAt(1, palette().color(QPalette::Highlight));
  p.fillRect(gradient_image.rect(), QBrush(gradient));

  p.setCompositionMode(QPainter::CompositionMode_DestinationIn);
  p.drawImage(0, 0, scaled_mask);
  p.end();

  // The image is drawn in device pixels, so the device pixel ratio is only set when it's done.
  gradient_image.setDevicePixelRatio(device_pixel_ratio);
  pixmap_gradient_ = QPixmap::fromImage(gradient_image);

}

void VolumeSlider::slotAnimTimer() {

  if (anim_enter_) {
    ++anim_count_;
    update();
    if (anim_count_ == ANIM_MAX - 1) timer_anim_->stop();
  }
  else {
    --anim_count_;
    update();
    if (anim_count_ == 0) timer_anim_->stop();
  }

}

void VolumeSlider::changeEvent(QEvent *e) {

  switch (e->type()) {
    case QEvent::PaletteChange:{
      // The gradient goes from the window color to the highlight color.
      generateGradient(width());
      // The handle doesn't depend on the widget width, so it's only drawn again when the highlight color changed.
      if (previous_theme_highlight_color_ != palette().color(QPalette::Highlight)) {
        previous_theme_highlight_color_ = palette().color(QPalette::Highlight);
        drawVolumeSliderHandle();
      }
      if (previous_theme_text_color_ != palette().color(QPalette::WindowText)) {
        previous_theme_text_color_ = palette().color(QPalette::WindowText);
        pixmap_inset_ = drawVolumePixmap(width());
      }
      update();
      break;
    }
    case QEvent::FontChange:
      UpdateVolumeFont();
      update();
      break;
    default:
      break;
  }

  SliderSlider::changeEvent(e);

}

void VolumeSlider::UpdateVolumeFont() {

  // The volume is drawn with a small font, which fits in the space above the track.
  volume_font_ = font();
  volume_font_.setPixelSize(9);

}

QPixmap VolumeSlider::drawVolumePixmap(const int pixmap_width) const {

  const int width_scaled = pixmap_width > 0 ? pixmap_width : kArtworkWidth;
  // The pixmap has device pixels, so the lines are sharp on high DPI screens.
  const qreal device_pixel_ratio = devicePixelRatioF();
  QPixmap pixmap(qRound(width_scaled * device_pixel_ratio), qRound(kArtworkHeight * device_pixel_ratio));
  pixmap.setDevicePixelRatio(device_pixel_ratio);
  pixmap.fill(Qt::transparent);
  QPainter painter(&pixmap);
  QPen pen(palette().color(QPalette::WindowText), 0.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
  painter.setPen(pen);

  painter.setRenderHint(QPainter::Antialiasing);
  painter.setRenderHint(QPainter::SmoothPixmapTransform);

  // Scale the fixed-size artwork horizontally to the widget width.
  const qreal scale = static_cast<qreal>(width_scaled) / kArtworkWidth;
  auto scale_x = [scale](const int x) { return qRound(scale * x); };

  // Draw volume control pixmap
  QPolygon poly;
  poly << QPoint(scale_x(kArtworkTrackLeft), 21) << QPoint(scale_x(kArtworkTrackRight), 21) << QPoint(scale_x(kArtworkTrackRight), 7) << QPoint(scale_x(kArtworkTrackLeft), 16) << QPoint(scale_x(kArtworkTrackLeft), 21);
  painter.drawPolygon(poly);
  painter.drawLine(scale_x(kArtworkTrackLeft), 29, scale_x(kArtworkTrackRight), 29);

  // Return QPixmap
  return pixmap;

}

void VolumeSlider::drawVolumeSliderHandle() {

  QImage pixmapHandle(u":/pictures/volumeslider-handle.png"_s);
  QImage pixmapHandleGlow(u":/pictures/volumeslider-handle_glow.png"_s);

  QImage pixmapHandleGlow_image(pixmapHandleGlow.size(), QImage::Format_ARGB32_Premultiplied);
  QPainter painter(&pixmapHandleGlow_image);

  painter.setRenderHint(QPainter::Antialiasing);
  painter.setRenderHint(QPainter::SmoothPixmapTransform);

  // Repaint volume slider handle glow image with theme highlight color
  painter.fillRect(pixmapHandleGlow_image.rect(), QBrush(palette().color(QPalette::Highlight)));
  painter.setCompositionMode(QPainter::CompositionMode_DestinationIn);
  painter.drawImage(0, 0, pixmapHandleGlow);

  // Overlay the volume slider handle image
  painter.setCompositionMode(QPainter::CompositionMode_SourceAtop);
  painter.drawImage(0, 0, pixmapHandle);

  // BEGIN Calculate handle animation pixmaps for mouse-over effect
  float opacity = 0.0F;
  const float step = 1.0F / ANIM_MAX;
  QImage dst;
  handle_pixmaps_.clear();
  for (int i = 0; i < ANIM_MAX; ++i) {
    dst = pixmapHandle.copy();

    QPainter p(&dst);
    p.setOpacity(opacity);
    p.drawImage(0, 0, pixmapHandleGlow_image);
    p.end();

    handle_pixmaps_.append(QPixmap::fromImage(dst));
    opacity += step;
  }
  // END

}

void VolumeSlider::enterEvent(QEnterEvent *e) {

  Q_UNUSED(e)

  anim_enter_ = true;
  anim_count_ = 0;

  timer_anim_->start(ANIM_INTERVAL);

}

void VolumeSlider::leaveEvent(QEvent *e) {

  Q_UNUSED(e)

  // This can happen if you enter and leave the widget quickly
  if (anim_count_ == 0) anim_count_ = 1;

  anim_enter_ = false;
  timer_anim_->start(ANIM_INTERVAL);

}

void VolumeSlider::contextMenuEvent(QContextMenuEvent *e) {

  QHash<QAction*, int> values;
  QMenu menu;
  menu.setTitle(u"Volume"_s);
  values[menu.addAction(u"100%"_s)] = 100;
  values[menu.addAction(u"80%"_s)] = 80;
  values[menu.addAction(u"60%"_s)] = 60;
  values[menu.addAction(u"40%"_s)] = 40;
  values[menu.addAction(u"20%"_s)] = 20;
  values[menu.addAction(u"0%"_s)] = 0;

  QAction *ret = menu.exec(mapToGlobal(e->pos()));
  if (ret) {
    QSlider::setValue(values[ret]);
    Q_EMIT SliderReleased(values[ret]);
  }

}

void VolumeSlider::slideEvent(QMouseEvent *e) {

  // The position is mapped to the same track as the handle is drawn on, so the handle follows the mouse.
  const int track_left = trackLeft();
  QSlider::setValue(QStyle::sliderValueFromPosition(minimum(), maximum(), e->pos().x() - track_left, trackRight() - track_left));

}

void VolumeSlider::mousePressEvent(QMouseEvent *e) {

  if (e->button() != Qt::RightButton) {
    SliderSlider::mousePressEvent(e);
    slideEvent(e);
  }

}

void VolumeSlider::wheelEvent(QWheelEvent *e) {
  HandleWheel(e->angleDelta().y());
}
