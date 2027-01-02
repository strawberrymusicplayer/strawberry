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

#ifndef WAVEFORMPROXYSTYLE_H
#define WAVEFORMPROXYSTYLE_H

#include <QtGlobal>
#include <QObject>
#include <QProxyStyle>
#include <QByteArray>
#include <QPixmap>
#include <QPalette>
#include <QRect>
#include <QPoint>
#include <QStyle>

class QPainter;
class QSlider;
class QStyleOptionComplex;
class QStyleOptionSlider;
class QTimeLine;
class QWidget;
class QEvent;

class WaveformProxyStyle : public QProxyStyle {
  Q_OBJECT

 public:
  explicit WaveformProxyStyle(QSlider *slider, QObject *parent = nullptr);

  static constexpr int kWaveformMarginSize = 3;

  void ReloadSettings();

  bool is_showing() const { return show_; }

  void drawComplexControl(ComplexControl control, const QStyleOptionComplex *option, QPainter *painter, const QWidget *widget) const override;
  QRect subControlRect(ComplexControl cc, const QStyleOptionComplex *opt, SubControl sc, const QWidget *widget) const override;

  bool eventFilter(QObject *object, QEvent *event) override;

 public Q_SLOTS:
  void SetAlbumCoverColor(const QColor &color);
  void SetWaveformData(const QByteArray &data);

  void SetShowWaveform(const bool show);

 Q_SIGNALS:
  void WaveformShow(const bool show);

 private:
  enum class State {
    WaveformOn,
    WaveformOff,
    FadingToOn,
    FadingToOff
  };

 private:
  void NextState();

  void Render(const ComplexControl control, const QStyleOptionSlider *option, QPainter *painter, const QWidget *widget);
  void EnsureWaveformRendered();

 private Q_SLOTS:
  void FaderValueChanged(const qreal value);

 private:
  QSlider *slider_;

  bool show_;
  QColor color_;
  bool use_album_cover_color_;
  QColor album_cover_color_;
  QByteArray data_;

  State state_;
  QTimeLine *fade_timeline_;

  QPixmap fade_source_;
  QPixmap fade_target_;

  bool waveform_pixmap_dirty_;
  QPixmap waveform_pixmap_unplayed_;
  QPixmap waveform_pixmap_played_;
};

#endif  // WAVEFORMPROXYSTYLE_H
