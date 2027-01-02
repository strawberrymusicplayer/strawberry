/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2018-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <utility>

#include <QApplication>
#include <QCoreApplication>
#include <QHash>
#include <QList>
#include <QString>
#include <QUrl>
#include <QIcon>
#include <QAction>

#include <AppKit/NSCell.h>
#include <AppKit/NSMenu.h>
#include <AppKit/NSMenuItem.h>

#include "systemtrayiconutils.h"
#include "macsystemtrayicon.h"

#include "includes/mac_delegate.h"

#include "core/song.h"
#include "core/iconloader.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// The size of the dock tile is 128x128 points, this is the size in pixels on Retina screens.
constexpr int kIconSize = 256;

// Returns the text of the action for the dock menu, which has no mnemonics, so the '&' marking the mnemonic is removed, and "&&" is a literal '&'.
QString MenuItemText(const QAction *action) {

  const QString text = action->text();
  QString menu_item_text;
  menu_item_text.reserve(text.size());
  for (qsizetype i = 0; i < text.size(); ++i) {
    if (text.at(i) == u'&') {
      if (i + 1 < text.size() && text.at(i + 1) == u'&') {
        menu_item_text += u'&';
        ++i;
      }
      continue;
    }
    menu_item_text += text.at(i);
  }

  return menu_item_text;

}

// Returns whether the action has a check mark in the dock menu.
NSControlStateValue MenuItemState(const QAction *action) {
  return action->isCheckable() && action->isChecked() ? NSControlStateValueOn : NSControlStateValueOff;
}

}  // namespace

@interface Target :NSObject {
  QAction *action_;
}
- (id) initWithQAction: (QAction*)action;
- (void) clicked;
@end

@implementation Target  // <NSMenuValidation>
- (id) init {
  return [super init];
}

- (id) initWithQAction: (QAction*)action {
  action_ = action;
  return self;
}

- (BOOL) validateMenuItem: (NSMenuItem*)menuItem {
  Q_UNUSED(menuItem);
  // This is called when the menu is shown.
  return action_->isEnabled();
}

- (void) clicked {
  action_->trigger();
}
@end

class MacSystemTrayIconPrivate {
 public:
  MacSystemTrayIconPrivate()
      : mute_separator_(nil),
        mute_item_(nil),
        love_separator_(nil),
        love_item_(nil),
        mute_visible_(true),
        love_visible_(true) {
    dock_menu_ = [[NSMenu alloc] initWithTitle:@"DockMenu"];

    // This file is not built with automatic reference counting, so the objects which are allocated are released in the destructor, and the strings from toNSString() are autoreleased.
    const QString title = QCoreApplication::translate("MacSystemTrayIcon", "Now Playing");
    now_playing_ = [[NSMenuItem alloc] initWithTitle:title.toNSString() action:nullptr keyEquivalent:@""];
    now_playing_artist_ = [[NSMenuItem alloc] initWithTitle:@"Nothing to see here" action:nullptr keyEquivalent:@""];
    now_playing_title_ = [[NSMenuItem alloc] initWithTitle:@"Nothing to see here" action:nullptr keyEquivalent:@""];

    [dock_menu_ insertItem:now_playing_title_ atIndex:0];
    [dock_menu_ insertItem:now_playing_artist_ atIndex:0];
    [dock_menu_ insertItem:now_playing_ atIndex:0];

    // Don't look now.
    // This must be called after our custom NSApplicationDelegate has been set.
    [reinterpret_cast<AppDelegate*>([NSApp delegate]) setDockMenu:dock_menu_];

    ClearNowPlaying();
  }

  ~MacSystemTrayIconPrivate() {
    // The application delegate does not retain the dock menu, so it's removed from it before it's released.
    [reinterpret_cast<AppDelegate*>([NSApp delegate]) setDockMenu:nil];
    [now_playing_ release];
    [now_playing_artist_ release];
    [now_playing_title_ release];
    [mute_separator_ release];
    [mute_item_ release];
    [love_separator_ release];
    [love_item_ release];
    [dock_menu_ release];
    // The menu items do not retain their targets, so they are released after the menu.
    for (Target *target : std::as_const(targets_)) {
      [target release];
    }
  }

  NSMenuItem *CreateMenuItem(QAction *action) {
    // Create an object that can receive user clicks and pass them on to the QAction.
    Target *target = [[Target alloc] initWithQAction:action];
    targets_ << target;
    NSMenuItem *item = [[[NSMenuItem alloc] initWithTitle:MenuItemText(action).toNSString() action:@selector(clicked) keyEquivalent:@""] autorelease];
    [item setEnabled:action->isEnabled()];
    [item setState:MenuItemState(action)];
    [item setTarget:target];
    actions_[action] = item;
    return item;
  }

  void AddMenuItem(QAction *action) {
    [dock_menu_ addItem:CreateMenuItem(action)];
  }

  // Mute and love are added after the other items, they are retained since they are removed from the menu while they are not visible.
  void AddMuteAndLove(QAction *mute, QAction *love) {
    mute_separator_ = [[NSMenuItem separatorItem] retain];
    mute_item_ = [CreateMenuItem(mute) retain];
    love_separator_ = [[NSMenuItem separatorItem] retain];
    love_item_ = [CreateMenuItem(love) retain];
    mute_visible_ = mute->isVisible();
    love_visible_ = love->isVisible();
    UpdateMuteAndLove();
  }

  bool mute_visible() const { return mute_visible_; }

  void SetMuteVisible(const bool visible) {
    mute_visible_ = visible;
    UpdateMuteAndLove();
  }

  void SetLoveVisible(const bool visible) {
    love_visible_ = visible;
    UpdateMuteAndLove();
  }

  void ActionChanged(QAction *action) {
    NSMenuItem *item = actions_[action];
    // The text and check mark are changed like when the item was added, the action is also changed when it's enabled, disabled or checked.
    [item setTitle:MenuItemText(action).toNSString()];
    [item setState:MenuItemState(action)];
  }

  void ShowNowPlaying(const QString &artist, const QString &title) {
    ClearNowPlaying();  // Makes sure the order is consistent.
    [now_playing_artist_ setTitle:artist.toNSString()];
    [now_playing_title_ setTitle:title.toNSString()];
    title.isEmpty() ? HideItem(now_playing_title_) : ShowItem(now_playing_title_);
    artist.isEmpty() ? HideItem(now_playing_artist_) : ShowItem(now_playing_artist_);
    artist.isEmpty() && title.isEmpty() ? HideItem(now_playing_) : ShowItem(now_playing_);
  }

  void ClearNowPlaying() {
    // Hiding doesn't seem to work in the dock menu.
    HideItem(now_playing_);
    HideItem(now_playing_artist_);
    HideItem(now_playing_title_);
  }

 private:
  // Hiding doesn't work in the dock menu, so the items are removed with their separators, and the visible ones are added again in the same order.
  void UpdateMuteAndLove() {
    HideItem(mute_separator_);
    HideItem(mute_item_);
    HideItem(love_separator_);
    HideItem(love_item_);
    if (mute_visible_) {
      [dock_menu_ addItem:mute_separator_];
      [dock_menu_ addItem:mute_item_];
    }
    if (love_visible_) {
      [dock_menu_ addItem:love_separator_];
      [dock_menu_ addItem:love_item_];
    }
  }

  void HideItem(NSMenuItem *item) {
    if ([dock_menu_ indexOfItem:item] != -1) {
      [dock_menu_ removeItem:item];
    }
  }

  void ShowItem(NSMenuItem *item, int index = 0) {
    if ([dock_menu_ indexOfItem:item] == -1) {
      [dock_menu_ insertItem:item atIndex:index];
    }
  }

  QHash<QAction*, NSMenuItem*> actions_;
  QList<Target*> targets_;

  NSMenu *dock_menu_;
  NSMenuItem *now_playing_;
  NSMenuItem *now_playing_artist_;
  NSMenuItem *now_playing_title_;
  NSMenuItem *mute_separator_;
  NSMenuItem *mute_item_;
  NSMenuItem *love_separator_;
  NSMenuItem *love_item_;
  bool mute_visible_;
  bool love_visible_;

  Q_DISABLE_COPY(MacSystemTrayIconPrivate);
};

MacSystemTrayIcon::MacSystemTrayIcon(QObject *parent)
    : SystemTrayIconInterface(parent),
      normal_icon_(QPixmap(u":/pictures/strawberry.png"_s).scaled(kIconSize, kIconSize, Qt::KeepAspectRatio, Qt::SmoothTransformation)),
      grey_icon_(QPixmap(u":/pictures/strawberry-grey.png"_s).scaled(kIconSize, kIconSize, Qt::KeepAspectRatio, Qt::SmoothTransformation)),
      playing_icon_(u":/pictures/tiny-play.png"_s),
      paused_icon_(u":/pictures/tiny-pause.png"_s),
      trayicon_progress_(false),
      song_progress_(0) {

  QApplication::setWindowIcon(normal_icon_);

}

MacSystemTrayIcon::~MacSystemTrayIcon() {}

void MacSystemTrayIcon::setVisible(const bool visible) {
  Q_UNUSED(visible)
}

void MacSystemTrayIcon::SetTrayiconProgress(const bool enabled) {

  trayicon_progress_ = enabled;
  UpdateIcon();

}

void MacSystemTrayIcon::SetupMenu(QAction *previous, QAction *play, QAction *stop, QAction *stop_after, QAction *next, QAction *mute, QAction *love, QAction *quit) {

  p_ = std::make_unique<MacSystemTrayIconPrivate>();

  SetupMenuItem(previous);
  SetupMenuItem(play);
  SetupMenuItem(stop);
  SetupMenuItem(stop_after);
  SetupMenuItem(next);
  p_->AddMuteAndLove(mute, love);
  QObject::connect(mute, &QAction::changed, this, &MacSystemTrayIcon::ActionChanged);
  QObject::connect(love, &QAction::changed, this, &MacSystemTrayIcon::ActionChanged);
  Q_UNUSED(quit);  // Mac already has a Quit item.

}

void MacSystemTrayIcon::SetupMenuItem(QAction *action) {
  p_->AddMenuItem(action);
  QObject::connect(action, &QAction::changed, this, &MacSystemTrayIcon::ActionChanged);
}

void MacSystemTrayIcon::ShowPopup(const QString &summary, const QString &message, const int timeout) {

  Q_UNUSED(summary)
  Q_UNUSED(message)
  Q_UNUSED(timeout)

}

bool MacSystemTrayIcon::MuteEnabled() const {
  return p_ && p_->mute_visible();
}

void MacSystemTrayIcon::SetMuteEnabled(const bool enabled) {
  if (p_) p_->SetMuteVisible(enabled);
}

void MacSystemTrayIcon::MuteButtonStateChanged(const bool value) {
  Q_UNUSED(value)
}

void MacSystemTrayIcon::LoveVisibilityChanged(const bool value) {
  if (p_) p_->SetLoveVisible(value);
}

void MacSystemTrayIcon::LoveStateChanged(const bool value) {
  Q_UNUSED(value)
}

void MacSystemTrayIcon::UpdateIcon() {

  QApplication::setWindowIcon(SystemTrayIconUtils::CreateIcon(normal_icon_, grey_icon_, current_state_icon_, trayicon_progress_, song_progress_));

}

void MacSystemTrayIcon::ActionChanged() {

  QAction *action = qobject_cast<QAction*>(sender());
  p_->ActionChanged(action);

}

void MacSystemTrayIcon::SetPlaying(const bool enable_play_pause) {

  Q_UNUSED(enable_play_pause);

  current_state_icon_ = playing_icon_;
  UpdateIcon();

}

void MacSystemTrayIcon::SetPaused() {

  current_state_icon_ = paused_icon_;
  UpdateIcon();

}

void MacSystemTrayIcon::SetStopped() {

  current_state_icon_ = QPixmap();
  UpdateIcon();

}

void MacSystemTrayIcon::SetProgress(const int percentage) {

  song_progress_ = percentage;
  if (trayicon_progress_) UpdateIcon();

}

void MacSystemTrayIcon::ClearNowPlaying() {
  p_->ClearNowPlaying();
}

void MacSystemTrayIcon::SetNowPlaying(const Song &song, const QUrl &url) {
  Q_UNUSED(url)
  p_->ShowNowPlaying(song.artist(), song.PrettyTitle());
}
