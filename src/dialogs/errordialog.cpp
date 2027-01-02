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
#include <QTextDocument>
#include <QAbstractTextDocumentLayout>
#include <QTextCursor>
#include <QTextBlock>
#include <QTextFormat>
#include <QScrollBar>

#include "utilities/screenutils.h"

#include "errordialog.h"
#include "ui_errordialog.h"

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
  Utilities::ShowAndActivateWindow(this);

}

// Only the new message is added to the text, setting all of the text again for each message is very slow when there are many messages.
void ErrorDialog::ShowMessage(const QString &message) {

  if (message.isEmpty()) return;

  const QTextDocument *document = ui_->messages->document();
  QTextCursor cursor(ui_->messages->document());
  cursor.movePosition(QTextCursor::End);
  if (!document->isEmpty()) {
    QTextBlockFormat separator_format;
    separator_format.setProperty(QTextFormat::BlockTrailingHorizontalRulerWidth, QTextLength(QTextLength::PercentageLength, 100));
    cursor.insertBlock(separator_format, QTextCharFormat());
    cursor.insertBlock(QTextBlockFormat(), QTextCharFormat());
  }
  const QTextBlock message_block = cursor.block();
  cursor.insertText(message);
  ui_->messages->verticalScrollBar()->setValue(qRound(document->documentLayout()->blockBoundingRect(message_block).top()));

  if (QApplication::activeWindow()) {
    ShowDialog();
  }
  else if (!isVisible()) {
    showMinimized();
  }

}

// Clears the messages when the dialog is closed, this is also called when it is closed with Escape, which does not send a close event.
void ErrorDialog::done(const int r) {

  ui_->messages->clear();

  QDialog::done(r);

  setWindowModality(Qt::NonModal);

}
