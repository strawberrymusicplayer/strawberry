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

#ifndef ADDSTREAMDIALOG_H
#define ADDSTREAMDIALOG_H

#include <QDialog>
#include <QString>
#include <QUrl>

class QShowEvent;
class Ui_AddStreamDialog;

class AddStreamDialog : public QDialog {
  Q_OBJECT

 public:
  explicit AddStreamDialog(QWidget *parent = nullptr);
  ~AddStreamDialog() override;

  QUrl url() const;
  void set_url(const QUrl &url);

 protected:
  void showEvent(QShowEvent *e) override;

 private Q_SLOTS:
  void TextChanged(const QString &text);

 private:
  Ui_AddStreamDialog *ui_;
};

#endif  // ADDSTREAMDIALOG_H
