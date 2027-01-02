/*
 * Strawberry Music Player
 * Copyright 2026-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include "gtest_include.h"

#include <QColor>
#include <QImage>
#include <QPalette>
#include <QApplication>
#include <QDialog>
#include <QTimer>
#include <QWindow>
#include <QScopeGuard>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QTextEdit>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextBlock>
#include <QTextFormat>
#include <QScrollBar>
#include <QDialogButtonBox>
#include <QPushButton>
#include <QTest>

#include "dialogs/errordialog.h"

using namespace Qt::Literals::StringLiterals;

namespace {

class ErrorDialogTest : public ::testing::Test {
 protected:
  void SetUp() override {
    messages_ = dialog_.findChild<QTextEdit*>(u"messages"_s);
    ASSERT_TRUE(messages_);
  }

  // Shows two messages, so the dialog is open with both.
  void ShowMessages() {
    dialog_.ShowMessage(u"First error"_s);
    dialog_.ShowDialog();
    dialog_.ShowMessage(u"Second error"_s);
    ASSERT_TRUE(dialog_.isVisible());
    ASSERT_TRUE(messages_->toPlainText().contains(u"First error"_s));
    ASSERT_TRUE(messages_->toPlainText().contains(u"Second error"_s));
  }

  // Shows a new message, which should be the only message in the dialog.
  void ExpectOnlyNewMessage() {
    dialog_.ShowMessage(u"Third error"_s);
    dialog_.ShowDialog();
    EXPECT_FALSE(messages_->toPlainText().contains(u"First error"_s));
    EXPECT_FALSE(messages_->toPlainText().contains(u"Second error"_s));
    EXPECT_EQ(messages_->toPlainText(), u"Third error"_s);
  }

  ErrorDialog dialog_;
  QTextEdit *messages_ = nullptr;
};

TEST_F(ErrorDialogTest, EscapeClearsMessages) {

  ShowMessages();

  QTest::keyClick(&dialog_, Qt::Key_Escape);
  ASSERT_FALSE(dialog_.isVisible());

  ExpectOnlyNewMessage();

}

TEST_F(ErrorDialogTest, CloseButtonClearsMessages) {

  ShowMessages();

  QDialogButtonBox *buttonbox = dialog_.findChild<QDialogButtonBox*>(u"buttonbox"_s);
  ASSERT_TRUE(buttonbox);
  QPushButton *close_button = buttonbox->button(QDialogButtonBox::Close);
  ASSERT_TRUE(close_button);
  close_button->click();
  ASSERT_FALSE(dialog_.isVisible());

  ExpectOnlyNewMessage();

}

TEST_F(ErrorDialogTest, CloseClearsMessages) {

  ShowMessages();

  dialog_.close();
  ASSERT_FALSE(dialog_.isVisible());

  ExpectOnlyNewMessage();

}

// Regression test: line breaks in a message were shown as spaces, like in the details of an error from GStreamer.
TEST_F(ErrorDialogTest, LineBreaksAreShown) {

  const QString message = u"gstsouphttpsrc.c(1000): start (): /GstPipeline:pipeline\nNot Found (404), URL: http://example.com/?a=1&b=<2>"_s;
  dialog_.ShowMessage(message);
  EXPECT_EQ(message, messages_->toPlainText());

  // The other messages are still separated from it.
  dialog_.ShowMessage(u"Second error\nSecond line"_s);
  const QString text = messages_->toPlainText();
  EXPECT_TRUE(text.startsWith(message)) << text.toStdString();
  EXPECT_TRUE(text.endsWith(u"Second error\nSecond line"_s)) << text.toStdString();
  EXPECT_EQ(1, messages_->toHtml().count("<hr"_L1));

}

// Regression test: it was scrolled to the top for each message, so a new message was not visible when there were more messages than fit.
TEST_F(ErrorDialogTest, NewestMessageIsVisible) {

  dialog_.ShowMessage(u"Error 0"_s);
  dialog_.ShowDialog();
  EXPECT_EQ(0, messages_->verticalScrollBar()->value());

  for (int i = 1; i < 30; ++i) {
    dialog_.ShowMessage(u"Error %1"_s.arg(i));
  }
  QScrollBar *scrollbar = messages_->verticalScrollBar();
  ASSERT_GT(scrollbar->maximum(), 0);
  EXPECT_EQ(scrollbar->maximum(), scrollbar->value());

  // A message which doesn't fit is shown from its beginning.
  QStringList lines;
  for (int i = 0; i < 100; ++i) {
    lines << u"Line %1"_s.arg(i);
  }
  dialog_.ShowMessage(lines.join(u'\n'));
  const QTextCursor cursor = messages_->document()->find(u"Line 0"_s);
  ASSERT_FALSE(cursor.isNull());
  const QRect rect = messages_->cursorRect(cursor);
  EXPECT_GE(rect.top(), -1);
  EXPECT_LT(rect.top(), rect.height());

  // It starts at the top again after it was closed.
  dialog_.close();
  dialog_.ShowMessage(u"New error"_s);
  dialog_.ShowDialog();
  EXPECT_EQ(u"New error"_s, messages_->toPlainText());
  EXPECT_EQ(0, messages_->verticalScrollBar()->value());

}

// Regression test: the background of the messages was set when the dialog was created, so after changing to a dark theme, the text was white on a light background.
TEST_F(ErrorDialogTest, BackgroundChangesWithPalette) {

  dialog_.ShowMessage(u"Error"_s);
  dialog_.ShowDialog();

  const QPalette original_palette = QApplication::palette();
  const auto restore_palette = qScopeGuard([&original_palette]() { QApplication::setPalette(original_palette); });

  // The messages have the same background as the dialog, not the one for text fields.
  for (const QColor &window_color : {QColor(240, 240, 240), QColor(30, 30, 30)}) {
    QPalette palette = original_palette;
    palette.setColor(QPalette::Window, window_color);
    palette.setColor(QPalette::Base, Qt::red);
    QApplication::setPalette(palette);
    QCoreApplication::processEvents();
    const QImage image = messages_->grab().toImage();
    EXPECT_EQ(window_color.name().toStdString(), image.pixelColor(image.width() - 2, image.height() - 2).name().toStdString());
  }

}

// Regression test: an error shown while another dialog was modal was shown on top of it, but it was blocked, so it couldn't be closed.
TEST_F(ErrorDialogTest, CanBeClosedWhileAnotherDialogIsModal) {

  const auto click_close = [this]() {
    const QPushButton *button = dialog_.findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Close);
    QTest::mouseClick(dialog_.windowHandle(), Qt::LeftButton, Qt::NoModifier, button->mapTo(&dialog_, button->rect().center()));
  };

  QWidget window;
  window.show();

  // The error dialog is opened while the other dialog is open, or is open already.
  for (const bool visible_before : {false, true}) {
    SCOPED_TRACE(visible_before);

    if (visible_before) {
      dialog_.ShowMessage(u"First"_s);
      dialog_.ShowDialog();
      EXPECT_EQ(Qt::NonModal, dialog_.windowModality());
    }

    QDialog other_dialog(&window);
    bool closed = false;
    bool other_dialog_visible = false;
    QTimer::singleShot(0, &other_dialog, [this, &click_close, &other_dialog, &closed, &other_dialog_visible]() {
      dialog_.ShowMessage(u"Second"_s);
      dialog_.ShowDialog();
      click_close();
      closed = !dialog_.isVisible();
      other_dialog_visible = other_dialog.isVisible() && QApplication::activeModalWidget() == &other_dialog;
      other_dialog.reject();
    });
    other_dialog.exec();
    EXPECT_TRUE(closed);
    EXPECT_TRUE(other_dialog_visible);
    dialog_.close();
  }

  // It doesn't block the main window the next time.
  dialog_.ShowMessage(u"Third"_s);
  dialog_.ShowDialog();
  EXPECT_EQ(Qt::NonModal, dialog_.windowModality());
  EXPECT_EQ(nullptr, QApplication::activeModalWidget());

}

// The messages are added one at a time, they are shown as they are written, in order, with a separator between them.
TEST_F(ErrorDialogTest, MessagesAreSeparated) {

  const QStringList messages = QStringList() << u"First error"_s << u"<b>Second</b> &amp; error\nwith  two lines"_s << u"Third error"_s;
  for (const QString &message : messages) {
    dialog_.ShowMessage(message);
  }

  EXPECT_EQ(u"First error\n\n<b>Second</b> &amp; error\nwith  two lines\n\nThird error"_s, messages_->toPlainText());

  int separators = 0;
  for (QTextBlock block = messages_->document()->begin(); block.isValid(); block = block.next()) {
    if (block.blockFormat().hasProperty(QTextFormat::BlockTrailingHorizontalRulerWidth)) {
      EXPECT_TRUE(block.text().isEmpty());
      ++separators;
    }
  }
  EXPECT_EQ(2, separators);

}

}  // namespace
