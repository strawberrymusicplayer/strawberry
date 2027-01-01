/*
 * Strawberry Music Player
 * Copyright 2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <algorithm>

#include <QString>
#include <QStringList>
#include <QList>
#include <QFont>
#include <QSize>
#include <QScreen>
#include <QStyle>
#include <QLabel>
#include <QListWidget>
#include <QDialogButtonBox>
#include <QPushButton>
#include <QApplication>
#include <QKeyEvent>
#include <QTimer>

#include "dialogs/deleteconfirmationdialog.h"

using namespace Qt::Literals::StringLiterals;

namespace {

QStringList Files(const int count, const QString &name) {

  QStringList files;
  for (int i = 0; i < count; ++i) {
    files << QStringLiteral("/music/%1 %2.flac").arg(name).arg(i);
  }
  return files;

}

// The labels of the dialog with text, which are all except the label with the icon.
QList<QLabel*> TextLabels(const DeleteConfirmationDialog &dialog) {

  QList<QLabel*> labels;
  const QList<QLabel*> children = dialog.findChildren<QLabel*>(Qt::FindDirectChildrenOnly);
  for (QLabel *label : children) {
    if (!label->text().isEmpty()) labels << label;
  }
  return labels;

}

TEST(DeleteConfirmationDialogTest, ShowsFilesAndQuestion) {

  const QStringList files = Files(3, u"Song"_s);
  DeleteConfirmationDialog dialog(files);

  EXPECT_EQ(DeleteConfirmationDialog::tr("Delete files"), dialog.windowTitle());
  EXPECT_TRUE(dialog.isModal());

  QListWidget *list = dialog.findChild<QListWidget*>();
  ASSERT_TRUE(list);
  ASSERT_EQ(files.count(), list->count());
  for (int i = 0; i < files.count(); ++i) {
    EXPECT_EQ(files[i], list->item(i)->text());
  }
  EXPECT_EQ(QAbstractItemView::NoSelection, list->selectionMode());

  QDialogButtonBox *button_box = dialog.findChild<QDialogButtonBox*>();
  ASSERT_TRUE(button_box);
  EXPECT_EQ(QDialogButtonBox::Yes | QDialogButtonBox::Cancel, button_box->standardButtons());

}

TEST(DeleteConfirmationDialogTest, TextIsBoldAndLarger) {

  DeleteConfirmationDialog dialog(Files(3, u"Song"_s));

  const QList<QLabel*> labels = TextLabels(dialog);
  ASSERT_EQ(2, labels.count());
  EXPECT_EQ(DeleteConfirmationDialog::tr("The following files will be deleted from disk:"), labels[0]->text());
  EXPECT_EQ(DeleteConfirmationDialog::tr("Are you sure you want to continue?"), labels[1]->text());

  const Qt::TextInteractionFlags text_interaction_flags(dialog.style()->styleHint(QStyle::SH_MessageBox_TextInteractionFlags, nullptr, &dialog));
  for (QLabel *label : labels) {
    const QFont label_font = label->font();
    EXPECT_TRUE(label_font.bold());
    EXPECT_EQ(QFont().pointSize() + 4, label_font.pointSize());
    EXPECT_EQ(text_interaction_flags, label->textInteractionFlags());
    EXPECT_EQ(QMargins(0, 0, 0, 0), label->contentsMargins());
  }

}

TEST(DeleteConfirmationDialogTest, IconHasMessageBoxSize) {

  DeleteConfirmationDialog dialog(Files(3, u"Song"_s));

  QLabel *label_icon = nullptr;
  const QList<QLabel*> children = dialog.findChildren<QLabel*>(Qt::FindDirectChildrenOnly);
  for (QLabel *label : children) {
    if (label->text().isEmpty()) label_icon = label;
  }
  ASSERT_TRUE(label_icon);

  // With older Qt versions, QIcon does not scale a smaller pixmap up, so expect the size the icon has for the message box size, like in QMessageBox.
  const int icon_size = dialog.style()->pixelMetric(QStyle::PM_MessageBoxIconSize, nullptr, &dialog);
  const QSize expected_size = dialog.style()->standardIcon(QStyle::SP_MessageBoxWarning, nullptr, &dialog).actualSize(QSize(icon_size, icon_size));
  const QPixmap pixmap = label_icon->pixmap();
  ASSERT_FALSE(pixmap.isNull());
  EXPECT_EQ(expected_size, pixmap.deviceIndependentSize().toSize());

}

// The dialog is at least as large as the list needs, but at most half as wide and two thirds as high as the screen.
void ExpectMinimumSize(const QStringList &files) {

  DeleteConfirmationDialog dialog(files);
  QListWidget *list = dialog.findChild<QListWidget*>();
  ASSERT_TRUE(list);
  QScreen *screen = dialog.screen();
  ASSERT_TRUE(screen);

  const int expected_width = std::min(list->sizeHintForColumn(0) + 100, static_cast<int>(screen->geometry().width() / 2.0));
  const int expected_height = std::min((list->sizeHintForRow(0) * list->count()) + 160, static_cast<int>(screen->geometry().height() / 1.5));
  EXPECT_GE(dialog.width(), expected_width);
  EXPECT_GE(dialog.height(), expected_height);
  EXPECT_EQ(QSize(0, 0), dialog.minimumSize());

}

TEST(DeleteConfirmationDialogTest, SizeFitsFewFiles) {

  ExpectMinimumSize(Files(3, u"Song"_s));

}

TEST(DeleteConfirmationDialogTest, SizeIsLimitedByScreen) {

  ExpectMinimumSize(Files(200, QString(300, u'x')));

}

// Presses the key in the widget with the focus when the dialog is shown, and returns the button the dialog was closed with.
int ExecAndPressKey(DeleteConfirmationDialog *dialog, const Qt::Key key) {

  QTimer::singleShot(0, dialog, [dialog, key]() {
    QWidget *widget = dialog->focusWidget() ? dialog->focusWidget() : dialog;
    QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
    QApplication::sendEvent(widget, &press);
    QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
    QApplication::sendEvent(widget, &release);
  });
  // Closes the dialog when the key didn't.
  QTimer::singleShot(2000, dialog, [dialog]() { dialog->done(-1); });
  return dialog->exec();

}

// Regression test: the files were deleted when Enter was pressed, since "Yes" was the default button.
TEST(DeleteConfirmationDialogTest, EnterAndSpaceCancel) {

  for (const Qt::Key key : {Qt::Key_Return, Qt::Key_Enter, Qt::Key_Space}) {
    DeleteConfirmationDialog dialog(Files(3, u"Song"_s));
    EXPECT_EQ(static_cast<int>(QDialogButtonBox::Cancel), ExecAndPressKey(&dialog, key)) << key;
  }

}

TEST(DeleteConfirmationDialogTest, YesIsReturnedWhenClicked) {

  DeleteConfirmationDialog dialog(Files(3, u"Song"_s));
  QPushButton *button_yes = dialog.findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Yes);
  ASSERT_TRUE(button_yes);
  QTimer::singleShot(0, button_yes, &QPushButton::click);
  EXPECT_EQ(static_cast<int>(QDialogButtonBox::Yes), dialog.exec());

}

}  // namespace
