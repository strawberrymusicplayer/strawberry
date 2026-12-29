/*
 * Strawberry Music Player
 * Copyright 2022-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef SAVEPLAYLISTSDIALOG_H
#define SAVEPLAYLISTSDIALOG_H

#include <QDialog>
#include <QString>
#include <QStringList>

class Ui_SavePlaylistsDialog;

class SavePlaylistsDialog : public QDialog {
  Q_OBJECT

 public:
  explicit SavePlaylistsDialog(const QStringList &types, const QString &default_extension, QWidget *parent = nullptr);
  ~SavePlaylistsDialog() override;

  QString path() const;
  QString extension() const;

 protected:
  void accept() override;

 private Q_SLOTS:
  void SelectPath();
  void PathChanged(const QString &text);

 private:
  Ui_SavePlaylistsDialog *ui_;
};

#endif  // SAVEPLAYLISTSDIALOG_H
