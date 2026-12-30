/***************************************************************************
                       sliderslider.h
                        -------------------
   begin                : Dec 15 2003
   copyright            : (C) 2003 by Mark Kretschmann
   email                : markey@web.de
   copyright            : (C) 2005 by Gábor Lehel
   email                : illissius@gmail.com
   copyright            : (C) 2018-2023 by Jonas Kvinge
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

#ifndef SLIDERSLIDER_H
#define SLIDERSLIDER_H

#include <QObject>
#include <QSlider>

class QMouseEvent;
class QWheelEvent;

class SliderSlider : public QSlider {
  Q_OBJECT

 public:
  explicit SliderSlider(const Qt::Orientation orientation, QWidget *parent, const int max = 0);

  int value() const { return adjustValue(QSlider::value()); }

  virtual void SetValue(const uint new_value);
  virtual void setValue(int new_value);

 Q_SIGNALS:
  void SliderReleased(const int);

 protected:
  virtual void slideEvent(QMouseEvent *e);
  void mouseMoveEvent(QMouseEvent *e) override;
  void mousePressEvent(QMouseEvent *e) override;
  void mouseReleaseEvent(QMouseEvent *e) override;
  void wheelEvent(QWheelEvent *e) override;

  bool sliding_;
  bool wheeling_;

  int adjustValue(int v) const;

 private:
  bool outside_;
  int prev_value_;

  SliderSlider(const SliderSlider&);
  SliderSlider &operator=(const SliderSlider&);
};

#endif  // SLIDERSLIDER_H
