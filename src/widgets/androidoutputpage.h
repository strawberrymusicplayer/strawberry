// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef ANDROIDOUTPUTPAGE_H
#define ANDROIDOUTPUTPAGE_H

#include <optional>

#include <QWidget>

#include "includes/shared_ptr.h"
#include "engine/upnpdiscovery_android.h"

class QButtonGroup;
class QCloseEvent;
class QHideEvent;
class QLabel;
class QKeyEvent;
class QShowEvent;
class QVBoxLayout;
class Player;
class AlarmPlayer;

class AndroidOutputPage : public QWidget {
  Q_OBJECT

 public:
  AndroidOutputPage(SharedPtr<Player> player, AlarmPlayer *alarm, QWidget *parent = nullptr);

 Q_SIGNALS:
  void Closed();

 protected:
  void showEvent(QShowEvent *event) override;
  void hideEvent(QHideEvent *event) override;
  void closeEvent(QCloseEvent *event) override;
  void keyPressEvent(QKeyEvent *event) override;

 private:
  void AddRow(const QString &name, const std::optional<UpnpRenderer> &renderer);
  void RestoreSelection();
  void Select(const std::optional<UpnpRenderer> &renderer);

  SharedPtr<Player> player_;
  AlarmPlayer *alarm_;
  UpnpDiscovery discovery_;
  QWidget *contents_;
  QVBoxLayout *rows_;
  QLabel *status_;
  QButtonGroup *group_;
  int found_ = 0;
  bool selecting_ = false;
};

#endif  // ANDROIDOUTPUTPAGE_H
