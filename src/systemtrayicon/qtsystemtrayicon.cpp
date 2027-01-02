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

#include <algorithm>

#include <QObject>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QScreen>
#include <QList>
#include <QMetaObject>
#include <QSystemTrayIcon>
#include <QAction>
#include <QMenu>
#include <QIcon>
#include <QString>
#include <QUrl>

#ifdef HAVE_DBUS
#  include <QDBusConnection>
#  include <QDBusConnectionInterface>
#  include <QDBusServiceWatcher>
#endif

#include "core/song.h"
#include "core/iconloader.h"
#include "systemtrayiconutils.h"
#include "qtsystemtrayicon.h"

using namespace Qt::Literals::StringLiterals;

namespace {
constexpr int kSystemTrayIconSize = 48;
#ifdef HAVE_DBUS
constexpr char kStatusNotifierWatcherService[] = "org.kde.StatusNotifierWatcher";
#endif
}  // namespace

QtSystemTrayIcon::QtSystemTrayIcon(QObject *parent)
    : SystemTrayIconInterface(parent),
      system_tray_icon_(nullptr),
#ifdef HAVE_DBUS
      status_notifier_watcher_(nullptr),
#endif
      menu_(new QMenu),
      icon_normal_(IconLoader::Load(u"strawberry"_s)),
      icon_grey_(IconLoader::Load(u"strawberry-grey"_s)),
      icon_playing_(QIcon(u":/pictures/tiny-play.png"_s)),
      icon_paused_(QIcon(u":/pictures/tiny-pause.png"_s)),
      action_play_pause_(nullptr),
      action_stop_(nullptr),
      action_stop_after_this_track_(nullptr),
      action_mute_(nullptr),
      action_love_(nullptr),
      device_pixel_ratio_(MaxDevicePixelRatio()),
      trayicon_progress_(false),
      song_progress_(0) {

#ifdef HAVE_DBUS
  WatchStatusNotifierWatcher();
#endif

  CreateSystemTrayIcon();
  system_tray_icon_->setIcon(icon_normal_);
  system_tray_icon_->setToolTip(QCoreApplication::applicationName());

  // The icon is drawn for the highest device pixel ratio of the screens, since the screen of the system tray is not known, so it's drawn again when the screens change.
  const QList<QScreen*> screens = QGuiApplication::screens();
  for (QScreen *screen : screens) {
    WatchScreen(screen);
  }
  QObject::connect(qGuiApp, &QGuiApplication::screenAdded, this, [this](QScreen *screen) {
    WatchScreen(screen);
    UpdateDevicePixelRatioLater();
  });
  QObject::connect(qGuiApp, &QGuiApplication::screenRemoved, this, &QtSystemTrayIcon::UpdateDevicePixelRatioLater);

}

QtSystemTrayIcon::~QtSystemTrayIcon() {
  delete menu_;
}

void QtSystemTrayIcon::CreateSystemTrayIcon() {

  system_tray_icon_ = new QSystemTrayIcon(this);
  QObject::connect(system_tray_icon_, &QSystemTrayIcon::activated, this, &QtSystemTrayIcon::Clicked);

}

#ifdef HAVE_DBUS

bool QtSystemTrayIcon::StatusNotifierWatcherIsRegistered() {

  const QDBusConnectionInterface *dbus_interface = QDBusConnection::sessionBus().interface();
  return dbus_interface && dbus_interface->isServiceRegistered(QLatin1String(kStatusNotifierWatcherService));

}

// On X11 Qt only uses the StatusNotifierItem system tray when the StatusNotifierWatcher is registered when the icon is created, so the icon has to be created again when it's registered later, like when the system tray is started after Strawberry.
// On other platforms Qt always uses it, and adds the icon when the StatusNotifierWatcher is registered.
// It's watched before it's checked, so it can't be missed when it's registered in between.
void QtSystemTrayIcon::WatchStatusNotifierWatcher() {

  if (QGuiApplication::platformName() != "xcb"_L1) return;

  status_notifier_watcher_ = new QDBusServiceWatcher(QLatin1String(kStatusNotifierWatcherService), QDBusConnection::sessionBus(), QDBusServiceWatcher::WatchForRegistration, this);
  if (StatusNotifierWatcherIsRegistered()) {
    delete status_notifier_watcher_;
    status_notifier_watcher_ = nullptr;
    return;
  }

  QObject::connect(status_notifier_watcher_, &QDBusServiceWatcher::serviceRegistered, this, &QtSystemTrayIcon::StatusNotifierWatcherRegistered);

}

// This is only needed once, since the new icon is added again by Qt when the system tray is restarted.
void QtSystemTrayIcon::StatusNotifierWatcherRegistered() {

  QObject::disconnect(status_notifier_watcher_, nullptr, this, nullptr);
  status_notifier_watcher_->deleteLater();
  status_notifier_watcher_ = nullptr;

  const QIcon icon = system_tray_icon_->icon();
  const QString tooltip = system_tray_icon_->toolTip();
  QMenu *context_menu = system_tray_icon_->contextMenu();
  const bool visible = system_tray_icon_->isVisible();

  delete system_tray_icon_;
  CreateSystemTrayIcon();

  system_tray_icon_->setIcon(icon);
  system_tray_icon_->setToolTip(tooltip);
  system_tray_icon_->setContextMenu(context_menu);
  system_tray_icon_->setVisible(visible);

}

#endif  // HAVE_DBUS

void QtSystemTrayIcon::InitPixmaps() {

  if (pixmap_normal_.isNull() || pixmap_normal_.devicePixelRatioF() != device_pixel_ratio_) {
    pixmap_normal_ = icon_normal_.pixmap(QSize(kSystemTrayIconSize, kSystemTrayIconSize), device_pixel_ratio_, QIcon::Normal);
  }

  if (pixmap_grey_.isNull() || pixmap_grey_.devicePixelRatioF() != device_pixel_ratio_) {
    if (icon_grey_.isNull()) {
      pixmap_grey_ = icon_normal_.pixmap(QSize(kSystemTrayIconSize, kSystemTrayIconSize), device_pixel_ratio_, QIcon::Disabled);
    }
    else {
      pixmap_grey_ = icon_grey_.pixmap(QSize(kSystemTrayIconSize, kSystemTrayIconSize), device_pixel_ratio_, QIcon::Disabled);
    }
  }

  if (pixmap_playing_.isNull() || pixmap_playing_.devicePixelRatioF() != device_pixel_ratio_) {
    const QList<QSize> sizes = icon_playing_.availableSizes();
    pixmap_playing_ = icon_playing_.pixmap(sizes.isEmpty() ? QSize(16, 16) : sizes.at(0));
    pixmap_playing_.setDevicePixelRatio(device_pixel_ratio_);
  }

  if (pixmap_paused_.isNull() || pixmap_paused_.devicePixelRatioF() != device_pixel_ratio_) {
    const QList<QSize> sizes = icon_paused_.availableSizes();
    pixmap_paused_ = icon_paused_.pixmap(sizes.isEmpty() ? QSize(16, 16) : sizes.at(0));
    pixmap_paused_.setDevicePixelRatio(device_pixel_ratio_);
  }

}

qreal QtSystemTrayIcon::MaxDevicePixelRatio() {

  qreal device_pixel_ratio = 1.0;
  const QList<QScreen*> screens = QGuiApplication::screens();
  for (const QScreen *screen : screens) {
    device_pixel_ratio = std::max(device_pixel_ratio, screen->devicePixelRatio());
  }

  return device_pixel_ratio;

}

void QtSystemTrayIcon::WatchScreen(QScreen *screen) {

  // There is no signal for the device pixel ratio, it changes with the logical DPI, or on Wayland with the geometry, which is in device independent pixels.
  QObject::connect(screen, &QScreen::logicalDotsPerInchChanged, this, &QtSystemTrayIcon::UpdateDevicePixelRatioLater);
  QObject::connect(screen, &QScreen::geometryChanged, this, &QtSystemTrayIcon::UpdateDevicePixelRatioLater);

}

void QtSystemTrayIcon::UpdateDevicePixelRatioLater() {

  // Queued, so a removed screen is no longer in the screens, and the screens are updated.
  QMetaObject::invokeMethod(this, &QtSystemTrayIcon::UpdateDevicePixelRatio, Qt::QueuedConnection);

}

void QtSystemTrayIcon::UpdateDevicePixelRatio() {

  const qreal device_pixel_ratio = MaxDevicePixelRatio();
  if (qFuzzyCompare(device_pixel_ratio, device_pixel_ratio_)) return;

  device_pixel_ratio_ = device_pixel_ratio;
  UpdateIcon();

}

void QtSystemTrayIcon::SetTrayiconProgress(const bool enabled) {

  trayicon_progress_ = enabled;
  UpdateIcon();

}

void QtSystemTrayIcon::SetupMenu(QAction *previous, QAction *play, QAction *stop, QAction *stop_after, QAction *next, QAction *mute, QAction *love, QAction *quit) {

  // Creating new actions and connecting them to old ones.
  // This allows us to use old actions without displaying shortcuts that can not be used when Strawberry's window is hidden
  menu_->addAction(previous->icon(), previous->text(), previous, &QAction::trigger);
  action_play_pause_ = menu_->addAction(play->icon(), play->text(), play, &QAction::trigger);
  action_play_pause_->setEnabled(play->isEnabled());
  action_stop_ = menu_->addAction(stop->icon(), stop->text(), stop, &QAction::trigger);
  action_stop_->setEnabled(stop->isEnabled());
  action_stop_after_this_track_ = menu_->addAction(stop_after->icon(), stop_after->text(), stop_after, &QAction::trigger);
  action_stop_after_this_track_->setEnabled(stop_after->isEnabled());
  menu_->addAction(next->icon(), next->text(), next, &QAction::trigger);

  menu_->addSeparator();
  action_mute_ = menu_->addAction(mute->icon(), mute->text(), mute, &QAction::trigger);
  action_mute_->setCheckable(true);
  action_mute_->setChecked(mute->isChecked());

  menu_->addSeparator();
  action_love_ = menu_->addAction(love->icon(), love->text(), love, &QAction::trigger);
  action_love_->setVisible(love->isVisible());
  action_love_->setEnabled(love->isEnabled());
  menu_->addSeparator();
  menu_->addAction(quit->icon(), quit->text(), quit, &QAction::trigger);

  system_tray_icon_->setContextMenu(menu_);

}

void QtSystemTrayIcon::Clicked(const QSystemTrayIcon::ActivationReason activation_reason) {

  switch (activation_reason) {
    case QSystemTrayIcon::Trigger:
      Q_EMIT ShowHide();
      break;

    case QSystemTrayIcon::MiddleClick:
      Q_EMIT PlayPause();
      break;

    default:
      break;
  }

}

bool QtSystemTrayIcon::MessagesAreMarkup() {

#if defined(Q_OS_UNIX) && !defined(Q_OS_MACOS)
  // Qt uses the StatusNotifierItem system tray on other platforms than X11, and on X11 when the StatusNotifierWatcher is registered.
  // It sends the messages as D-Bus notifications, and notification servers read the body of the notification as markup.
  if (QGuiApplication::platformName() != "xcb"_L1) return true;
#  ifdef HAVE_DBUS
  return StatusNotifierWatcherIsRegistered();
#  else
  return false;
#  endif
#else
  // The messages are shown as plain text.
  return false;
#endif

}

QString QtSystemTrayIcon::PopupMessage(const QString &message) {

  return MessagesAreMarkup() ? message.toHtmlEscaped() : message;

}

void QtSystemTrayIcon::ShowPopup(const QString &summary, const QString &message, const int timeout) {
  if (IsSystemTrayAvailable()) system_tray_icon_->showMessage(summary, PopupMessage(message), QSystemTrayIcon::NoIcon, timeout);
}

void QtSystemTrayIcon::UpdateIcon() {

  InitPixmaps();
  system_tray_icon_->setIcon(SystemTrayIconUtils::CreateIcon(pixmap_normal_, pixmap_grey_, current_state_icon_, trayicon_progress_, song_progress_));

}

void QtSystemTrayIcon::SetPlaying(const bool enable_play_pause) {

  current_state_icon_ = pixmap_playing_;

  UpdateIcon();

  action_stop_->setEnabled(true);
  action_stop_after_this_track_->setEnabled(true);
  action_play_pause_->setIcon(IconLoader::Load(u"media-playback-pause"_s));
  action_play_pause_->setText(tr("Pause"));
  action_play_pause_->setEnabled(enable_play_pause);

}

void QtSystemTrayIcon::SetPaused() {

  current_state_icon_ = pixmap_paused_;
  UpdateIcon();

  action_stop_->setEnabled(true);
  action_stop_after_this_track_->setEnabled(true);
  action_play_pause_->setIcon(IconLoader::Load(u"media-playback-start"_s));
  action_play_pause_->setText(tr("Play"));

  action_play_pause_->setEnabled(true);

}

void QtSystemTrayIcon::SetStopped() {

  current_state_icon_ = QPixmap();
  UpdateIcon();

  action_stop_->setEnabled(false);
  action_stop_after_this_track_->setEnabled(false);
  action_play_pause_->setIcon(IconLoader::Load(u"media-playback-start"_s));
  action_play_pause_->setText(tr("Play"));

  action_play_pause_->setEnabled(true);

  action_love_->setEnabled(false);

}

void QtSystemTrayIcon::SetProgress(const int percentage) {

  if (percentage == song_progress_) return;

  song_progress_ = percentage;

  if (trayicon_progress_) UpdateIcon();

}

void QtSystemTrayIcon::MuteButtonStateChanged(const bool value) {
  if (action_mute_) action_mute_->setChecked(value);
}

void QtSystemTrayIcon::SetNowPlaying(const Song &song, const QUrl &url) {
  Q_UNUSED(url)
  system_tray_icon_->setToolTip(song.PrettyTitleWithArtist());
}

void QtSystemTrayIcon::ClearNowPlaying() {
  system_tray_icon_->setToolTip(QCoreApplication::applicationName());
}

void QtSystemTrayIcon::LoveVisibilityChanged(const bool value) {
  if (action_love_) action_love_->setVisible(value);
}

void QtSystemTrayIcon::LoveStateChanged(const bool value) {
  if (action_love_) action_love_->setEnabled(value);
}
