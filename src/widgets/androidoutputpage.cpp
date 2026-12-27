// SPDX-License-Identifier: GPL-3.0-or-later

#include "androidoutputpage.h"

#include <QButtonGroup>
#include <QCloseEvent>
#include <QHideEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QPointer>
#include <QRadioButton>
#include <QScrollArea>
#include <QShowEvent>
#include <QVBoxLayout>

#include "alarm/alarmbridge_android.h"
#include "alarm/alarmplayer_android.h"
#include "core/player.h"
#include "widgets/androidwidgets.h"
#include "widgets/scrollarea_android.h"

AndroidOutputPage::AndroidOutputPage(SharedPtr<Player> player, AlarmPlayer *alarm, QWidget *parent)
    : QWidget(parent), player_(player), alarm_(alarm), discovery_(this), contents_(nullptr), rows_(nullptr), status_(new QLabel(this)), group_(nullptr) {
  setWindowTitle(tr("Audio output"));
  auto *layout = new QVBoxLayout(this);
  AndroidWidgets::ScrollPage page = AndroidWidgets::CreateScrollPage(this);
  contents_ = page.contents;
  rows_ = page.layout;
  rows_->setAlignment(Qt::AlignTop);
  layout->addWidget(page.area);
  status_->setWordWrap(true);
  layout->addWidget(status_);
  AndroidScrollArea::EnableForContents(page.area);
  QObject::connect(&discovery_, &UpnpDiscovery::RendererFound, this, [this](const UpnpRenderer &renderer) {
    ++found_;
    AddRow(renderer.name, renderer);
  });
  QObject::connect(&discovery_, &UpnpDiscovery::Finished, this, [this]() {
    status_->setText(found_ == 0 ? tr("No network players found. Check that the player is on and connected to the same network.") : tr("Network playback does not use this phone's equalizer or effects."));
  });
}

void AndroidOutputPage::showEvent(QShowEvent *event) {
  QWidget::showEvent(event);
  if (selecting_) return;
  while (QLayoutItem *item = rows_->takeAt(0)) {
    delete item->widget();
    delete item;
  }
  delete group_;
  group_ = new QButtonGroup(this);
  group_->setExclusive(true);
  found_ = 0;
  AddRow(tr("This phone"), std::nullopt);
  status_->setText(tr("Searching for network players..."));
  QString error;
  if (!discovery_.Start(&error)) status_->setText(error);
}

void AndroidOutputPage::hideEvent(QHideEvent *event) {
  discovery_.Stop();
  QWidget::hideEvent(event);
}

void AndroidOutputPage::closeEvent(QCloseEvent *event) {
  QWidget::closeEvent(event);
  if (event->isAccepted()) Q_EMIT Closed();
}

void AndroidOutputPage::keyPressEvent(QKeyEvent *event) {
  if (event->key() == Qt::Key_Back || event->key() == Qt::Key_Escape) {
    event->accept();
    close();
    return;
  }
  QWidget::keyPressEvent(event);
}

void AndroidOutputPage::AddRow(const QString &name, const std::optional<UpnpRenderer> &renderer) {
  QRadioButton *row = AndroidWidgets::CreateChoiceRow(name, contents_);
  row->setProperty("outputId", renderer ? renderer->udn : QString());
  group_->addButton(row);
  row->setChecked(renderer ? renderer->udn == player_->AndroidOutputId() : !player_->HasAndroidNetworkOutput());
  rows_->addWidget(row);
  QObject::connect(row, &QRadioButton::clicked, this, [this, renderer]() { Select(renderer); });
}

void AndroidOutputPage::RestoreSelection() {
  for (QAbstractButton *button : group_->buttons()) {
    button->setChecked(button->property("outputId").toString() == player_->AndroidOutputId());
  }
}

void AndroidOutputPage::Select(const std::optional<UpnpRenderer> &renderer) {
  if (selecting_) return;
  if (alarm_->is_active() || AlarmBridge::IsAlarmSounding()) {
    RestoreSelection();
    status_->setText(tr("Audio output cannot be changed while an alarm is active."));
    return;
  }
  selecting_ = true;
  contents_->setEnabled(false);
  status_->setText(tr("Changing audio output..."));
  const QPointer<AndroidOutputPage> guard(this);
  player_->SwitchAndroidOutput(renderer, [guard](const bool success) {
    if (!guard) return;
    guard->selecting_ = false;
    guard->contents_->setEnabled(true);
    if (success) {
      if (!guard->isHidden()) guard->close();
    }
    else {
      guard->RestoreSelection();
      guard->status_->setText(guard->tr("Could not change the audio output."));
    }
  });
}
