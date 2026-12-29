/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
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

#include "config.h"

#include <algorithm>
#include <utility>

#include <QObject>
#include <QWidget>
#include <QList>
#include <QString>
#include <QSize>
#include <QIcon>
#include <QPixmap>
#include <QImage>
#include <QAction>
#include <QTimer>

#include <windows.h>
#include <commctrl.h>
#include <shobjidl.h>

#include "core/logging.h"
#include "windows7thumbbar.h"

namespace {
constexpr int kIconSize = 16;
constexpr int kMaxButtonCount = 7;
}  // namespace

// Creates a list of buttons in the taskbar icon for this window.
Windows7ThumbBar::Windows7ThumbBar(QWidget *widget)
    : QObject(widget),
      widget_(widget),
      timer_(new QTimer(this)),
      button_created_message_id_(0),
      taskbar_list_(nullptr) {

  timer_->setSingleShot(true);
  timer_->setInterval(300);
  QObject::connect(timer_, &QTimer::timeout, this, &Windows7ThumbBar::ActionChanged);

}

Windows7ThumbBar::~Windows7ThumbBar() {

  if (taskbar_list_) {
    taskbar_list_->Release();
    taskbar_list_ = nullptr;
  }

}

// You must call this in the parent widget's constructor before returning to the event loop.  If an action is nullptr it becomes a spacer.
void Windows7ThumbBar::SetActions(const QList<QAction*> &actions) {

  // The taskbar supports a limited number of buttons, and the buttons are set up in arrays of that size.
  actions_ = actions;
  if (actions_.count() > kMaxButtonCount) {
    qLog(Warning) << "Only" << kMaxButtonCount << "thumbbar buttons are supported, ignoring" << actions_.count() - kMaxButtonCount << "actions";
    actions_ = actions_.mid(0, kMaxButtonCount);
  }

  for (QAction *action : std::as_const(actions_)) {
    if (action) {
      QObject::connect(action, &QAction::changed, this, &Windows7ThumbBar::ActionChangedTriggered);
    }
  }

}

ITaskbarList3 *Windows7ThumbBar::CreateTaskbarList() {

  ITaskbarList3 *taskbar_list = nullptr;

  HRESULT hr = CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_ITaskbarList3, reinterpret_cast<void**>(&taskbar_list));
  if (hr != S_OK) {
    qLog(Warning) << "Error creating the ITaskbarList3 interface" << Qt::hex << DWORD(hr);
    return nullptr;
  }

  hr = taskbar_list->HrInit();
  if (hr != S_OK) {
    qLog(Warning) << "Error initializing taskbar list" << Qt::hex << DWORD(hr);
    taskbar_list->Release();
    return nullptr;
  }

  return taskbar_list;

}

void Windows7ThumbBar::SetupButton(const QAction *action, THUMBBUTTON *button) {

  if (action) {
    // The icon is created in the size for the scale factor of the window, otherwise it's scaled up by the taskbar on displays with a scale factor.
    const QPixmap pixmap = action->icon().pixmap(QSize(kIconSize, kIconSize), widget_->devicePixelRatioF());
    button->hIcon = pixmap.isNull() ? nullptr : pixmap.toImage().toHICON();
    button->dwFlags = action->isEnabled() ? THBF_ENABLED : THBF_DISABLED;
    // szTip holds 260 wchar_t - clamp so a long tooltip can't overflow the fixed buffer.
    // The text can have an "&" for the shortcut key, which the tooltip doesn't have.
    const QString tooltip = action->toolTip();
    const int n = std::min<qsizetype>(tooltip.length(), 259);
    tooltip.left(n).toWCharArray(button->szTip);
    button->szTip[n] = L'\0';

    if (!action->isVisible()) {
      button->dwFlags = THUMBBUTTONFLAGS(button->dwFlags | THBF_HIDDEN);
    }
    button->dwMask = THUMBBUTTONMASK(THB_ICON | THB_TOOLTIP | THB_FLAGS);
  }
  else {
    button->hIcon = nullptr;
    button->szTip[0] = L'\0';
    button->dwFlags = THBF_NOBACKGROUND;
    button->dwMask = THUMBBUTTONMASK(THB_FLAGS);
  }

}

// Call this from the parent's winEvent() function.
void Windows7ThumbBar::HandleWinEvent(MSG *msg) {

  if (button_created_message_id_ == 0) {
    // Compute the value for the TaskbarButtonCreated message
    button_created_message_id_ = RegisterWindowMessageA(LPCSTR("TaskbarButtonCreated"));
    qLog(Debug) << "TaskbarButtonCreated message ID registered" << button_created_message_id_;
  }

  if (msg->message == button_created_message_id_) {

    if (taskbar_list_) {
      taskbar_list_->Release();
    }

    taskbar_list_ = CreateTaskbarList();
    if (!taskbar_list_) return;

    // Add the buttons
    THUMBBUTTON buttons[kMaxButtonCount];
    for (int i = 0; i < actions_.count(); ++i) {
      const QAction *action = actions_[i];
      THUMBBUTTON *button = &buttons[i];
      button->iId = static_cast<UINT>(i);
      SetupButton(action, button);
    }

    qLog(Debug) << "Adding" << actions_.count() << "buttons";
    HRESULT hr = taskbar_list_->ThumbBarAddButtons(reinterpret_cast<HWND>(widget_->winId()), static_cast<UINT>(actions_.count()), buttons);
    if (hr != S_OK) {
      qLog(Debug) << "Failed to add buttons" << Qt::hex << DWORD(hr);
    }

    for (int i = 0; i < actions_.count(); ++i) {
      if (buttons[i].hIcon) {
        DestroyIcon(buttons[i].hIcon);
      }
    }

  }
  // A thumbbar button sends a WM_COMMAND message with THBN_CLICKED, other WM_COMMAND messages don't activate a button.
  else if (msg->message == WM_COMMAND && HIWORD(msg->wParam) == THBN_CLICKED) {
    const int button_id = LOWORD(msg->wParam);

    if (button_id >= 0 && button_id < actions_.count()) {
      if (actions_[button_id]) {
        qLog(Debug) << "Button activated";
        actions_[button_id]->activate(QAction::Trigger);
      }
    }
  }

}

void Windows7ThumbBar::ActionChangedTriggered() {
  if (!timer_->isActive()) timer_->start();
}

void Windows7ThumbBar::ActionChanged() {

  if (!taskbar_list_) return;

  qLog(Debug) << "Updating" << actions_.count() << "buttons";

  THUMBBUTTON buttons[kMaxButtonCount];
  for (int i = 0; i < actions_.count(); ++i) {
    QAction *action = actions_[i];
    THUMBBUTTON *button = &buttons[i];

    button->iId = static_cast<UINT>(i);
    SetupButton(action, button);
  }

  HRESULT hr = taskbar_list_->ThumbBarUpdateButtons(reinterpret_cast<HWND>(widget_->winId()), static_cast<UINT>(actions_.count()), buttons);
  if (hr != S_OK) {
    qLog(Debug) << "Failed to update buttons" << Qt::hex << DWORD(hr);
  }

  for (int i = 0; i < actions_.count(); ++i) {
    if (buttons[i].hIcon) {
      DestroyIcon(buttons[i].hIcon);
    }
  }

}
