/*
 * Strawberry Music Player
 * Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <limits>

#include <QApplication>
#include <QWidget>
#include <QLineEdit>
#include <QObject>
#include <QAbstractItemView>
#include <QTreeView>
#include <QHeaderView>
#include <QScrollBar>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QModelIndex>
#include <QMetaObject>
#include <QMetaProperty>
#include <QMetaType>
#include <QVariant>
#include <QByteArray>
#include <QString>
#include <QTextDocument>
#include <QLocale>
#include <QPainter>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QToolTip>
#include <QWhatsThis>
#include <QtEvents>

#include "playlist.h"
#include "queueditemdelegate.h"
#include "playlistdelegatebase.h"

using namespace Qt::Literals::StringLiterals;

namespace {
// The value an editor was last set to from the model.
constexpr char kModelValueProperty[] = "model_value";
}  // namespace

const int PlaylistDelegateBase::kMinHeight = 19;

PlaylistDelegateBase::PlaylistDelegateBase(QObject *parent, const QString &suffix)
    : QueuedItemDelegate(parent), view_(qobject_cast<QTreeView*>(parent)), suffix_(suffix) {}

QString PlaylistDelegateBase::displayText(const QVariant &value, const QLocale &locale) const {

  Q_UNUSED(locale)

  QString text;

  switch (value.metaType().id()) {
    case QMetaType::Int:{
      int v = value.toInt();
      if (v > 0) text = QString::number(v);
      break;
    }
    case QMetaType::Long:
    case QMetaType::LongLong:{
      qint64 v = value.toLongLong();
      if (v > 0) text = QString::number(v);
      break;
    }
    case QMetaType::Float:
    case QMetaType::Double:{
      double v = value.toDouble();
      if (v > 0) text = QString::number(v);
      break;
    }
    default:
      text = value.toString();
      break;
  }

  if (!text.isNull() && !suffix_.isNull()) text += QLatin1Char(' ') + suffix_;
  return text;

}

QSize PlaylistDelegateBase::sizeHint(const QStyleOptionViewItem &option, const QModelIndex &idx) const {

  QSize size = QueuedItemDelegate::sizeHint(option, idx);

  // Base the height on the font instead of the actual text.
  // Characters missing from the font (e.g. "→") are drawn using a fallback font which can be taller, and since the playlist view uses uniform row heights, the first row would otherwise change the height of all rows.
  QStyleOptionViewItem opt = option;
  initStyleOption(&opt, idx);
  opt.text = QStringLiteral("Ag");
  const QStyle *style = opt.widget ? opt.widget->style() : QApplication::style();
  size.setHeight(style->sizeFromContents(QStyle::CT_ItemViewItem, &opt, QSize(), opt.widget).height());

  if (size.height() < kMinHeight) size.setHeight(kMinHeight);
  return size;

}

void PlaylistDelegateBase::paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &idx) const {

  QueuedItemDelegate::paint(painter, Adjusted(option, idx), idx);

  // Stop after indicator
  if (idx.column() == static_cast<int>(Playlist::Column::Title)) {
    if (idx.data(Playlist::Role_StopAfter).toBool()) {
      QRect rect(option.rect);
      rect.setRight(rect.right() - queue_indicator_size(idx));

      DrawBox(painter, rect, option.font, tr("stop"));
    }
  }

}

void PlaylistDelegateBase::setEditorData(QWidget *editor, const QModelIndex &idx) const {

  // This is also called each time the row is updated while editing, like when playback is paused or the next track starts.
  // What the user has typed is kept, and when the value is the same, the editor is left alone, so the selected text and the cursor position are kept too.
  const QByteArray property_name = editor->metaObject()->userProperty().name();
  const QVariant model_value = editor->property(kModelValueProperty);
  if (model_value.isValid() && (editor->property(property_name.constData()) != model_value || idx.data(Qt::EditRole) == model_value)) return;

  // A line edit holds 32767 characters by default, a longer value, like a comment with lyrics, would be cut off when the editor is closed.
  if (QLineEdit *line_edit = qobject_cast<QLineEdit*>(editor)) {
    line_edit->setMaxLength(std::numeric_limits<int>::max());
  }

  QueuedItemDelegate::setEditorData(editor, idx);
  editor->setProperty(kModelValueProperty, editor->property(property_name.constData()));

}

QStyleOptionViewItem PlaylistDelegateBase::Adjusted(const QStyleOptionViewItem &option, const QModelIndex &idx) const {

  if (!view_) return option;

  QPoint top_left(-view_->horizontalScrollBar()->value(), -view_->verticalScrollBar()->value());

  if (view_->header()->logicalIndexAt(top_left) != idx.column()) {
    return option;
  }

  QStyleOptionViewItem ret(option);

  if (idx.data(Playlist::Role_IsCurrent).toBool()) {
    // Move the text in a bit on the first column for the song that's currently playing
    ret.rect.setLeft(ret.rect.left() + 20);
  }

  return ret;

}

bool PlaylistDelegateBase::helpEvent(QHelpEvent *event, QAbstractItemView *view, const QStyleOptionViewItem &option, const QModelIndex &idx) {

  // This function is copied from QAbstractItemDelegate, and changed to show displayText() in the tooltip, rather than the index's naked Qt::ToolTipRole text.

  Q_UNUSED(option);

  if (!event || !view) return false;

  QString text = displayText(idx.data(), QLocale::system());

  // Special case: we want newlines in the comment tooltip
  if (idx.column() == static_cast<int>(Playlist::Column::Comment)) {
    text = idx.data(Qt::ToolTipRole).toString().toHtmlEscaped();
    text.replace("\\r\\n"_L1, "<br />"_L1);
    text.replace("\\n"_L1, "<br />"_L1);
    text.replace("\r\n"_L1, "<br />"_L1);
    text.replace("\n"_L1, "<br />"_L1);
    // Text without a tag is shown as plain text, with the escaped characters as they are.
    if (!text.isEmpty()) text = "<qt>"_L1 + text + "</qt>"_L1;
  }
  else if (Qt::mightBeRichText(text)) {
    // The text is never HTML, so show the tags instead of using them.
    text = "<qt>"_L1 + text.toHtmlEscaped() + "</qt>"_L1;
  }

  if (text.isEmpty() || !event) return false;

  switch (event->type()) {
    case QEvent::ToolTip:{
      QSize real_text = sizeHint(option, idx);
      QRect displayed_text = view->visualRect(idx);
      bool is_elided = displayed_text.width() < real_text.width();
      if (is_elided) {
        QToolTip::showText(event->globalPos(), text, view);
      }
      else {  // in case that another text was previously displayed
        QToolTip::hideText();
      }
      return true;
    }

    case QEvent::QueryWhatsThis:
      return true;

    case QEvent::WhatsThis:
      QWhatsThis::showText(event->globalPos(), text, view);
      return true;

    default:
      break;
  }
  return false;

}
