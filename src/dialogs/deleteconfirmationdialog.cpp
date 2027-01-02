/*
 * Strawberry Music Player
 * Copyright 2020-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QGuiApplication>
#include <QWindow>
#include <QScreen>
#include <QString>
#include <QStringList>
#include <QStyle>
#include <QFont>
#include <QDialogButtonBox>
#include <QAbstractButton>
#include <QPushButton>
#include <QGridLayout>
#include <QScrollArea>
#include <QAbstractItemView>
#include <QListWidget>
#include <QLabel>


#include "deleteconfirmationdialog.h"

namespace {

// The text is larger than the text of the list.
constexpr int kTextPointSizeIncrease = 4;

// The space around the list for the icon, the text and the buttons.
constexpr int kListExtraWidth = 100;
constexpr int kListExtraHeight = 160;

// The dialog is at most half as wide and two thirds as high as the screen.
constexpr double kScreenWidthDivisor = 2.0;
constexpr double kScreenHeightDivisor = 1.5;

}  // namespace

DeleteConfirmationDialog::DeleteConfirmationDialog(const QStringList &files, QWidget *parent)
    : QDialog(parent, Qt::Dialog | Qt::WindowTitleHint | Qt::CustomizeWindowHint | Qt::WindowCloseButtonHint),
      button_box_(new QDialogButtonBox(this)) {

  setModal(true);
  setWindowTitle(tr("Delete files"));
  setWindowIcon(style()->standardIcon(QStyle::SP_MessageBoxWarning, nullptr, this));

  const int icon_size = style()->pixelMetric(QStyle::PM_MessageBoxIconSize, nullptr, this);
  QLabel *label_icon = new QLabel(this);
  label_icon->setPixmap(style()->standardIcon(QStyle::SP_MessageBoxWarning, nullptr, this).pixmap(icon_size, icon_size));
  label_icon->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

  const Qt::TextInteractionFlags text_interaction_flags(style()->styleHint(QStyle::SH_MessageBox_TextInteractionFlags, nullptr, this));
  auto create_text_label = [this, text_interaction_flags](const QString &text) {
    QLabel *label = new QLabel(this);
    QFont label_font = label->font();
    label_font.setBold(true);
    label_font.setPointSize(label_font.pointSize() + kTextPointSizeIncrease);
    label->setTextInteractionFlags(text_interaction_flags);
    label->setContentsMargins(0, 0, 0, 0);
    label->setFont(label_font);
    label->setText(text);
    return label;
  };

  QLabel *label_text_top = create_text_label(tr("The following files will be deleted from disk:"));

  QListWidget *list = new QListWidget(this);
  list->setSelectionMode(QAbstractItemView::NoSelection);
  list->addItems(files);

  QLabel *label_text_bottom = create_text_label(tr("Are you sure you want to continue?"));

  button_box_->setStandardButtons(QDialogButtonBox::Yes|QDialogButtonBox::Cancel);
  QObject::connect(button_box_, &QDialogButtonBox::clicked, this, &DeleteConfirmationDialog::ButtonClicked);

  // Without a default button, Qt uses the first one, then the files would be deleted when Enter is pressed by mistake.
  QPushButton *button_cancel = button_box_->button(QDialogButtonBox::Cancel);
  button_cancel->setDefault(true);
  button_cancel->setFocus();

  // Add layout
  QGridLayout *grid = new QGridLayout(this);
  grid->addWidget(label_icon,        0, 0, 2, 1, Qt::AlignTop);
  grid->addWidget(label_text_top,    0, 1, 1, 1);
  grid->addWidget(list,              1, 1, 1, 2);
  grid->addWidget(label_text_bottom, 2, 1, 1, 2);
  grid->addWidget(button_box_,       3, 1, 1, 2, Qt::AlignRight);
  grid->setSizeConstraint(QLayout::SetNoConstraint);
  setLayout(grid);

  // Set size of dialog
  int max_width = 0;
  int max_height = 0;
  QScreen *screen = this->screen();
  if (screen) {
    max_width = static_cast<int>(static_cast<double>(screen->geometry().width()) / kScreenWidthDivisor);
    max_height = static_cast<int>(static_cast<double>(screen->geometry().height()) / kScreenHeightDivisor);
  }
  const int min_width = std::min(list->sizeHintForColumn(0) + kListExtraWidth, max_width);
  const int min_height = std::min((list->sizeHintForRow(0) * list->count()) + kListExtraHeight, max_height);
  setMinimumSize(min_width, min_height);
  adjustSize();
  setMinimumSize(0, 0);

}

void DeleteConfirmationDialog::ButtonClicked(QAbstractButton *button) {

  done(button_box_->standardButton(button));

}

QDialogButtonBox::StandardButton DeleteConfirmationDialog::warning(const QStringList &files, QWidget *parent) {

  DeleteConfirmationDialog box(files, parent);
  return static_cast<QDialogButtonBox::StandardButton>(box.exec());

}
