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

#include "addstreamdialog.h"
#include "ui_addstreamdialog.h"

#include <QUrl>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QDialogButtonBox>
#include <QShowEvent>

AddStreamDialog::AddStreamDialog(QWidget *parent) : QDialog(parent), ui_(new Ui_AddStreamDialog) {

  ui_->setupUi(this);

  QObject::connect(ui_->url, &QLineEdit::textChanged, this, &AddStreamDialog::TextChanged);
  TextChanged(QString());

}

AddStreamDialog::~AddStreamDialog() { delete ui_; }

QUrl AddStreamDialog::url() const {
  return QUrl(ui_->url->text().trimmed());
}

void AddStreamDialog::set_url(const QUrl &url) {
  ui_->url->setText(url.toString());
}

void AddStreamDialog::showEvent(QShowEvent *e) {

  if (!e->spontaneous()) {
    ui_->url->setFocus();
    ui_->url->selectAll();
  }

  QDialog::showEvent(e);

}

void AddStreamDialog::TextChanged(const QString &text) {

  Q_UNUSED(text)

  const QUrl stream_url = url();
  ui_->button_box->button(QDialogButtonBox::Ok)->setEnabled(stream_url.isValid() && !stream_url.scheme().isEmpty() && !stream_url.host().isEmpty());

}
