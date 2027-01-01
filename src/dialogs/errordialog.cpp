/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2017-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include "config.h"

#include <QWidget>
#include <QApplication>
#include <QString>
#include <QIcon>
#include <QPixmap>
#include <QStyle>
#include <QLabel>
#include <QTextEdit>

#include "utilities/screenutils.h"

#include "errordialog.h"
#include "ui_errordialog.h"

using namespace Qt::Literals::StringLiterals;

ErrorDialog::ErrorDialog(QWidget *parent)
    : QDialog(parent),
      ui_(new Ui_ErrorDialog) {

  ui_->setupUi(this);

  QIcon warning_icon(style()->standardIcon(QStyle::SP_MessageBoxWarning));
  QPixmap warning_pixmap(warning_icon.pixmap(48));

  ui_->messages->viewport()->setAutoFillBackground(false);
  ui_->icon->setPixmap(warning_pixmap);

}

ErrorDialog::~ErrorDialog() {
  delete ui_;
}

// An application modal dialog blocks all other windows, so the error dialog couldn't be closed, unless it's modal too and shown after it.
// The dialog is hidden first, since the modality only changes when it's shown again.
void ErrorDialog::ShowDialog() {

  QWidget *active_window = QApplication::activeWindow();
  if (active_window && screen() && active_window->screen() && screen() != active_window->screen()) {
    Utilities::CenterWidgetOnScreen(active_window->screen(), this);
  }
  const QWidget *modal_widget = QApplication::activeModalWidget();
  if (modal_widget && modal_widget != this && modal_widget->windowModality() == Qt::ApplicationModal) {
    hide();
    setWindowModality(Qt::ApplicationModal);
  }
  setWindowState((windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
  show();
  raise();
  activateWindow();

}

void ErrorDialog::ShowMessage(const QString &message) {

  if (message.isEmpty()) return;

  current_messages_ << message;
  UpdateContent();

  if (QApplication::activeWindow()) {
    ShowDialog();
  }
  else if (!isVisible()) {
    showMinimized();
  }

}

// Clears the messages when the dialog is closed, this is also called when it is closed with Escape, which does not send a close event.
void ErrorDialog::done(const int r) {

  current_messages_.clear();
  UpdateContent();

  QDialog::done(r);

  setWindowModality(Qt::NonModal);

}

void ErrorDialog::UpdateContent() {

  QString html;
  for (qsizetype i = 0; i < current_messages_.size(); ++i) {
    if (i > 0) {
      html += "<hr/>"_L1;
    }
    if (i == current_messages_.size() - 1) {
      html += "<a name=\"newest\"></a>"_L1;
    }
    html += current_messages_.at(i).toHtmlEscaped().replace(u'\n', "<br/>"_L1);
  }
  ui_->messages->setHtml(html);
  ui_->messages->scrollToAnchor(u"newest"_s);

}
