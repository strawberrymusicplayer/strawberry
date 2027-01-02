/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2019-2027, Jonas Kvinge <jonas@jkvinge.net>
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
#include <chrono>

#include <QApplication>
#include <QGuiApplication>
#include <QWindow>
#include <QMetaObject>
#include <QScreen>
#include <QList>
#include <QWidget>
#include <QString>
#include <QImage>
#include <QPixmap>
#include <QBitmap>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QColor>
#include <QBrush>
#include <QCursor>
#include <QPen>
#include <QRect>
#include <QPoint>
#include <QFont>
#include <QTimer>
#include <QTimeLine>
#include <QBoxLayout>
#include <QLinearGradient>
#include <QRadialGradient>
#include <QGradient>
#include <QPointF>
#include <QFlags>
#include <QGraphicsOpacityEffect>
#include <QtEvents>

#ifdef HAVE_QPA_QPLATFORMNATIVEINTERFACE
#  include <qpa/qplatformnativeinterface.h>
#endif

#include "settings/settings.h"
#include "constants/notificationssettings.h"

#ifdef HAVE_LAYERSHELLQT
#  include <wayland-client.h>
#  include <LayerShellQt/Window>
#endif

#include "utilities/colorutils.h"
#include "osdpretty.h"
#include "ui_osdpretty.h"

#ifdef Q_OS_WIN32
#  include <windows.h>
#  include <dwmapi.h>
#endif

#ifdef Q_OS_WIN32
#  include "utilities/winutils.h"
#endif

using namespace Qt::Literals::StringLiterals;

namespace {

constexpr int kDropShadowSize = 13;
constexpr int kBorderRadius = 10;
constexpr int kMaxIconSize = 100;
constexpr int kSnapProximity = 20;
constexpr int kFadeDuration = 300;
constexpr qreal kHoverOpacity = 0.25;

// The alpha of the white gradient over the background, from the top to the bottom of the box.
constexpr int kGradientTopAlpha = 130;
constexpr int kGradientBottomAlpha = 50;

// The space left for the icon next to the text, and the margin around the OSD, when limiting its size to the screen.
constexpr int kIconSpace = 200;
constexpr int kScreenMargin = 100;

// The alpha of the black drop shadow for each pixel from the edge of the box outwards, the shadow is drawn with gradients, so it has device pixels on high DPI screens.
constexpr int kDropShadowAlpha[kDropShadowSize] = { 117, 96, 77, 59, 44, 32, 22, 15, 9, 6, 3, 2, 1 };

// Returns the gradient stops of the drop shadow, which starts at the position start of the gradient, and where each pixel outwards is pixel_length of the gradient.
QGradientStops DropShadowStops(const qreal start, const qreal pixel_length) {

  QGradientStops stops;
  stops.reserve(kDropShadowSize + 1);
  stops << QGradientStop(start, QColor(0, 0, 0, kDropShadowAlpha[0]));
  for (int i = 0; i < kDropShadowSize; ++i) {
    stops << QGradientStop(start + (i + 0.5) * pixel_length, QColor(0, 0, 0, kDropShadowAlpha[i]));
  }
  stops << QGradientStop(std::min(1.0, start + kDropShadowSize * pixel_length), QColor(0, 0, 0, 0));
  return stops;

}

#ifdef HAVE_LAYERSHELLQT
void LayerShellRegistryGlobal(void *data, wl_registry *registry, const uint32_t name, const char *interface, const uint32_t version) {

  Q_UNUSED(registry)
  Q_UNUSED(name)
  Q_UNUSED(version)

  if (qstrcmp(interface, "zwlr_layer_shell_v1") == 0) {
    *static_cast<bool*>(data) = true;
  }

}

void LayerShellRegistryGlobalRemove(void *data, wl_registry *registry, const uint32_t name) {

  Q_UNUSED(data)
  Q_UNUSED(registry)
  Q_UNUSED(name)

}

constexpr wl_registry_listener kLayerShellRegistryListener = { LayerShellRegistryGlobal, LayerShellRegistryGlobalRemove };
#endif

}  // namespace

// Wayland compositors don't let windows position themselves, so on Wayland the OSD is shown as a layer shell surface, which not all compositors support.
bool OSDPretty::IsLayerShellAvailable() {

#ifdef HAVE_LAYERSHELLQT
  // The compositor doesn't change while running, so only check once.
  static const bool available = []() {
    if (!qGuiApp || !QGuiApplication::platformName().startsWith("wayland"_L1)) return false;
    QNativeInterface::QWaylandApplication *wayland_application = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
    if (!wayland_application || !wayland_application->display()) return false;
    wl_display *display = wayland_application->display();

    // List the globals of the compositor on an own event queue, since Qt dispatches the default queue.
    bool layer_shell_found = false;
    wl_event_queue *queue = wl_display_create_queue(display);
    wl_display *display_wrapper = static_cast<wl_display*>(wl_proxy_create_wrapper(display));
    wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(display_wrapper), queue);
    wl_registry *registry = wl_display_get_registry(display_wrapper);
    wl_registry_add_listener(registry, &kLayerShellRegistryListener, &layer_shell_found);
    wl_display_roundtrip_queue(display, queue);
    wl_registry_destroy(registry);
    wl_proxy_wrapper_destroy(display_wrapper);
    wl_event_queue_destroy(queue);

    return layer_shell_found;
  }();

  return available;
#else
  return false;
#endif

}

OSDPretty::OSDPretty(const Mode mode, QWidget *parent)
    : QWidget(parent),
      ui_(new Ui_OSDPretty),
      mode_(mode),
      background_color_(OSDPrettySettings::kDefaultBackgroundColor),
      background_album_cover_color_(false),
      background_opacity_(OSDPrettySettings::kDefaultBackgroundOpacity),
      popup_screen_(nullptr),
      disable_duration_(OSDPrettySettings::kDefaultDisableDuration),
#ifdef HAVE_LAYERSHELLQT
      layer_shell_window_(nullptr),
      opacity_effect_(nullptr),
      layer_shell_dragging_(false),
      recreate_platform_window_queued_(false),
#endif
      timeout_(new QTimer(this)),
      popup_duration_(OSDSettings::kDefaultTimeout),
      fading_enabled_(OSDPrettySettings::kDefaultFading),
      fader_(new QTimeLine(kFadeDuration, this)),
      opacity_(1.0),
      hovered_(false),
      toggle_mode_(false) {

  setWindowTitle(u"OSDPretty"_s);
  setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::X11BypassWindowManagerHint);

  setAttribute(Qt::WA_TranslucentBackground, true);
  setAttribute(Qt::WA_X11NetWmWindowTypeNotification, true);
  setAttribute(Qt::WA_ShowWithoutActivating, true);

  ui_->setupUi(this);

  // Let the mouse events through to the OSD, the rich text labels accept mouse moves, so the OSD could not be dragged by its text.
  ui_->icon->setAttribute(Qt::WA_TransparentForMouseEvents, true);
  ui_->summary->setAttribute(Qt::WA_TransparentForMouseEvents, true);
  ui_->message->setAttribute(Qt::WA_TransparentForMouseEvents, true);

#ifdef Q_OS_WIN32
  // Don't show the window in the taskbar.  Qt::ToolTip does this too, but it adds an extra ugly shadow.
  int ex_style = GetWindowLong(reinterpret_cast<HWND>(winId()), GWL_EXSTYLE);
  ex_style |= WS_EX_NOACTIVATE;
  SetWindowLong(reinterpret_cast<HWND>(winId()), GWL_EXSTYLE, ex_style);
#endif

  // Mode settings
  switch (mode_) {
    case Mode::Popup:
      setCursor(QCursor(Qt::ArrowCursor));
      break;

    case Mode::Draggable:
      setCursor(QCursor(Qt::OpenHandCursor));
      break;
  }

  // Timeout
  timeout_->setSingleShot(true);
  QObject::connect(timeout_, &QTimer::timeout, this, &OSDPretty::hide);

  ui_->icon->setMaximumSize(kMaxIconSize, kMaxIconSize);

  // Fader
  QObject::connect(fader_, &QTimeLine::valueChanged, this, &OSDPretty::FaderValueChanged);
  QObject::connect(fader_, &QTimeLine::finished, this, &OSDPretty::FaderFinished);

  background_ = QPixmap(u":/pictures/osd_background.png"_s);

  // Set the margins to allow for the drop shadow
  QBoxLayout *l = qobject_cast<QBoxLayout*>(layout());
  QMargins margin = l->contentsMargins();
  margin.setTop(margin.top() + kDropShadowSize);
  margin.setBottom(margin.bottom() + kDropShadowSize);
  margin.setLeft(margin.left() + kDropShadowSize);
  margin.setRight(margin.right() + kDropShadowSize);
  l->setContentsMargins(margin);

  const QList<QScreen*> screens = QGuiApplication::screens();
  for (QScreen *screen : screens) {
    QObject::connect(screen, &QScreen::geometryChanged, this, [this, screen]() { ScreenGeometryChanged(screen); });
    QObject::connect(screen, &QScreen::availableGeometryChanged, this, [this, screen]() { ScreenGeometryChanged(screen); });
  }
  QObject::connect(qApp, &QApplication::screenAdded, this, &OSDPretty::ScreenAdded);
  QObject::connect(qApp, &QApplication::screenRemoved, this, &OSDPretty::ScreenRemoved);

#ifdef HAVE_LAYERSHELLQT
  InitLayerShell();
#endif

  Load();

}

OSDPretty::~OSDPretty() {
  delete ui_;
}

#ifdef HAVE_LAYERSHELLQT
void OSDPretty::InitLayerShell() {

  if (!IsLayerShellAvailable()) return;

  // The layer shell surface is created for the platform window, so create it before the window is shown.
  winId();
  if (!windowHandle()) return;

  layer_shell_window_ = LayerShellQt::Window::get(windowHandle());
  if (!layer_shell_window_) return;

  // Show the OSD above other windows without taking the keyboard focus, and without reserving space on the screen.
  // An exclusive zone of -1 places the OSD relative to the whole screen and not next to panels, so the margins are in the same coordinates as the screen geometry, which PopupGeometry() returns.
  // Qt doesn't know the space panels reserve on Wayland, so with an exclusive zone of 0 the compositor would place the OSD next to them, off by their size from the calculated position.
  layer_shell_window_->setScope(u"strawberry-osd"_s);
  layer_shell_window_->setLayer(LayerShellQt::Window::LayerOverlay);
  layer_shell_window_->setKeyboardInteractivity(LayerShellQt::Window::KeyboardInteractivityNone);
  layer_shell_window_->setExclusiveZone(-1);

  if (!opacity_effect_) {
    opacity_effect_ = new QGraphicsOpacityEffect(this);
    opacity_effect_->setEnabled(false);
    setGraphicsEffect(opacity_effect_);
  }

}

void OSDPretty::SetLayerShellPosition(QScreen *screen, const QPoint pos, const bool right_edge, const bool bottom_edge) {

  layer_shell_pos_ = pos;

  // The layer shell surface is placed on the screen of the window, which can only be changed before it is shown.
  if (screen && windowHandle() && windowHandle()->screen() != screen) {
    // A shown surface can't be moved to another screen, for example when the screen is changed in the settings or added back while the OSD is shown, so create it again, which places it on this screen.
    if (windowHandle()->isExposed()) {
      RecreateLayerShellSurface();
      return;
    }
    windowHandle()->setScreen(screen);
  }

  // Anchor to the right and bottom edges for the right and bottom edge positions, so the compositor keeps the OSD at the edge.
  LayerShellQt::Window::Anchors anchors;
  QMargins margins;
  if (right_edge) {
    anchors |= LayerShellQt::Window::AnchorRight;
  }
  else {
    anchors |= LayerShellQt::Window::AnchorLeft;
    margins.setLeft(pos.x());
  }
  if (bottom_edge) {
    anchors |= LayerShellQt::Window::AnchorBottom;
  }
  else {
    anchors |= LayerShellQt::Window::AnchorTop;
    margins.setTop(pos.y());
  }
  layer_shell_window_->setAnchors(anchors);
  layer_shell_window_->setMargins(margins);

  // The compositor applies the anchors and margins with the next commit of the surface, so repaint the OSD to commit them.
  if (isVisible()) update();

}

void OSDPretty::RecreateLayerShellSurface() {

  // A layer shell surface can't be moved to another screen, so hide the OSD and show it again, which creates the surface on popup_screen_ at popup_pos_.
  // Keep the time left before the OSD is hidden, and the opacity if it is fading, since showing it again starts them over.
  const bool timeout_active = timeout_->isActive();
  const int timeout_remaining = timeout_->remainingTime();
  const bool fader_running = fader_->state() == QTimeLine::Running;

  // Show it again without fading in, since it is already shown.
  const bool fading_enabled = fading_enabled_;
  fading_enabled_ = false;
  QWidget::setVisible(false);

  // Also create the platform window again, so it gets a new surface, otherwise the compositor can keep sending mouse positions relative to the surface on the other screen.
  RecreatePlatformWindow();

  QWidget::setVisible(true);
  fading_enabled_ = fading_enabled;

  if (timeout_active) {
    timeout_->start(timeout_remaining);
  }
  else {
    timeout_->stop();
  }
  if (fader_running) {
    SetOpacity(fader_->currentValue());
  }

}

void OSDPretty::RecreatePlatformWindow() {

  // Destroy the platform window and its backing store, and create the window again.
  // The layer shell is only set for the platform window when the layer shell window is created, so create that again too.
  // The layer shell window is a child of the window destroyed here, so delete it first.
  delete layer_shell_window_;
  layer_shell_window_ = nullptr;
  destroy();
  InitLayerShell();

}

void OSDPretty::RecreateHiddenPlatformWindow() {

  recreate_platform_window_queued_ = false;

  // The OSD can be shown again before this, then the platform window is created again the next time it is hidden.
  if (!isVisible() && layer_shell_window_) {
    RecreatePlatformWindow();
  }

}

QPoint OSDPretty::LayerShellPopupPos(const QRect geometry, const QPoint pos) const {

  // -1 means the right or bottom edge, like current_pos(), so the OSD stays at the edge when its size changes.
  return QPoint(pos.x() >= geometry.width() - width() ? -1 : pos.x(), pos.y() >= geometry.height() - height() ? -1 : pos.y());

}
#endif

QRect OSDPretty::PopupGeometry(QScreen *screen) const {

#ifdef HAVE_LAYERSHELLQT
  // The layer shell surface is placed relative to the whole screen, see InitLayerShell().
  if (layer_shell_window_) return screen->geometry();
#endif

  return screen->availableGeometry();

}

// Keeps the position within the geometry of the screen, the position is relative to the geometry.
QPoint OSDPretty::KeepOnScreen(const QRect geometry, const QPoint pos) const {

  // std::max() keeps the range valid if the OSD is still larger than the screen.
  return QPoint(std::clamp(pos.x(), 0, std::max(0, geometry.width() - width())), std::clamp(pos.y(), 0, std::max(0, geometry.height() - height())));

}

// Snaps the position to the horizontal center of the screen when it's near it, the position is relative to the geometry.
QPoint OSDPretty::SnapToCenter(const QRect geometry, const QPoint pos) const {

  const int center_x = (geometry.width() - width()) / 2;
  if (pos.x() > center_x - kSnapProximity && pos.x() < center_x + kSnapProximity) {
    return QPoint(center_x, pos.y());
  }

  return pos;

}

// Shows the OSD on the screen it's dragged to, and updates the size limits for it, so it fits on it before it's kept within its bounds.
void OSDPretty::SetDragScreen(QScreen *screen) {

  popup_screen_ = screen;
  popup_screen_name_ = screen->name();
  UpdateMaximumSize();
  layout()->activate();
  resize(sizeHint());

}

void OSDPretty::showEvent(QShowEvent *e) {

  // The settings are not loaded here, they are loaded with ReloadSettings(), otherwise unsaved changes to the preview in the settings dialog would be lost.

  UpdateMaximumSize();

  hovered_ = false;
  SetOpacity(fading_enabled_ ? 0.0 : 1.0);

  QWidget::showEvent(e);

  Reposition();

  if (fading_enabled_) {
    fader_->setDirection(QTimeLine::Forward);
    fader_->start();  // Timeout will be started in FaderFinished
  }
  else if (mode_ == Mode::Popup) {
    if (!disable_duration()) {
      timeout_->start(popup_duration_);
    }
    // Ensures it is above when showing the preview
    raise();
  }

}

void OSDPretty::ScreenAdded(QScreen *screen) {

  QObject::connect(screen, &QScreen::geometryChanged, this, [this, screen]() { ScreenGeometryChanged(screen); });
  QObject::connect(screen, &QScreen::availableGeometryChanged, this, [this, screen]() { ScreenGeometryChanged(screen); });

  // Show the OSD on the configured screen again when it is added back, also when it is shown right now.
  if (screen->name() == popup_screen_name_) {
    popup_screen_ = screen;
    if (isVisible()) {
      UpdateMaximumSize();
      Reposition();
    }
  }

}

void OSDPretty::ScreenRemoved(QScreen *screen) {

  // Fall back to another screen, but keep the configured screen name, so the OSD is shown on it again when it is added back.
  if (screen == popup_screen_) {
    popup_screen_ = current_screen();
    if (isVisible()) {
      UpdateMaximumSize();
      Reposition();
    }
  }

}

void OSDPretty::ScreenGeometryChanged(QScreen *screen) {

  // Position the OSD again when the size of its screen changes, so it stays on the screen and at the right or bottom edge.
  // This also updates the position of the layer shell surface used for dragging, which the compositor moves when it's anchored to the right or bottom edge.
  if (screen == popup_screen_ && isVisible()) {
    UpdateMaximumSize();
    Reposition();
  }

}

bool OSDPretty::IsTransparencyAvailable() const {

  if (qApp) {
    const QString platform = QGuiApplication::platformName();
#ifdef HAVE_QPA_QPLATFORMNATIVEINTERFACE
    if (platform == "xcb"_L1) {
      // On X11 the window can only be translucent while a compositing manager is running.
      QPlatformNativeInterface *native = QGuiApplication::platformNativeInterface();
      QScreen *screen = popup_screen_.isNull() ? QGuiApplication::primaryScreen() : popup_screen_.data();
      if (native && screen) {
        return native->nativeResourceForScreen(QByteArray("compositingEnabled"), screen);
      }
    }
#endif
    // Wayland compositors always composite the scene, so translucency is always available.
    if (platform.startsWith("wayland"_L1)) {
      return true;
    }
  }

#ifdef Q_OS_WIN32
  // On Windows translucency requires Desktop Window Manager composition to be enabled.
  BOOL composition_enabled = FALSE;
  if (SUCCEEDED(DwmIsCompositionEnabled(&composition_enabled))) {
    return composition_enabled != FALSE;
  }
#endif

  // For macOS (Quartz) and any other platform we assume translucency is available.
  return true;

}

void OSDPretty::Load() {

  Settings s;
  s.beginGroup(OSDPrettySettings::kSettingsGroup);
  foreground_color_ = QColor(static_cast<QRgb>(s.value(OSDPrettySettings::kForegroundColor, OSDPrettySettings::kDefaultForegroundColor).toInt()));
  background_color_ = QColor(static_cast<QRgb>(s.value(OSDPrettySettings::kBackgroundColor, OSDPrettySettings::kDefaultBackgroundColor).toInt()));
  background_album_cover_color_ = s.value(OSDPrettySettings::kBackgroundAlbumCoverColor, false).toBool();
  background_opacity_ = s.value(OSDPrettySettings::kBackgroundOpacity, OSDPrettySettings::kDefaultBackgroundOpacity).toDouble();
  font_.fromString(s.value(OSDPrettySettings::kFont, QLatin1String(OSDPrettySettings::kDefaultFont)).toString());
  disable_duration_ = s.value(OSDPrettySettings::kDisableDuration, OSDPrettySettings::kDefaultDisableDuration).toBool();
  fading_enabled_ = s.value(OSDPrettySettings::kFading, OSDPrettySettings::kDefaultFading).toBool();

  if (s.contains(OSDPrettySettings::kPopupScreen)) {
    popup_screen_name_ = s.value(OSDPrettySettings::kPopupScreen).toString();
    // Fall back to another screen if the configured screen is not available, but keep the configured screen name, so ScreenAdded() shows the OSD on it again when it is added back.
    QScreen *configured_screen = ScreenByName(popup_screen_name_);
    popup_screen_ = configured_screen ? configured_screen : current_screen();
  }
  else {
    popup_screen_ = current_screen();
    if (current_screen()) popup_screen_name_ = current_screen()->name();
  }

  if (s.contains(OSDPrettySettings::kPopupPos)) {
    popup_pos_ = s.value(OSDPrettySettings::kPopupPos).toPoint();
  }
  else {
    // Top right corner by default, -1 means the right edge, so it does not depend on the size of the OSD, which is not known before a message is set.
    popup_pos_.setX(-1);
    popup_pos_.setY(0);
  }

  // The screen can have changed while the OSD is shown, update the size limits before set_font() repositions a shown OSD.
  UpdateMaximumSize();

  set_font(font_);
  set_foreground_color(foreground_color());

  s.endGroup();

}

// The timeout is started when the OSD is shown or has faded in, so when the duration was disabled until now, it's started here for the shown OSD.
void OSDPretty::ReloadSettings() {

  Load();

  if (!isVisible()) return;

  update();
  if (mode_ == Mode::Popup && !disable_duration() && !timeout_->isActive() && fader_->state() != QTimeLine::Running) {
    timeout_->start(popup_duration_);
  }

}

QRect OSDPretty::BoxBorder() const {
  return rect().adjusted(kDropShadowSize, kDropShadowSize, -kDropShadowSize, -kDropShadowSize);
}

QColor OSDPretty::BoxColor() const {

  return background_album_cover_color_ && album_cover_color_.isValid() ? Utilities::ColorWithContrast(album_cover_color_, foreground_color_, 4.5F) : background_color_;

}

void OSDPretty::paintEvent(QPaintEvent *e) {

  Q_UNUSED(e)

#ifdef HAVE_LAYERSHELLQT
  // The painted buffer is committed with the pending screen, anchors and margins, so mouse positions are relative to this position from now on.
  layer_shell_committed_screen_ = popup_screen_;
  layer_shell_committed_pos_ = layer_shell_pos_;
#endif

  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing);

  QRect box(BoxBorder());

  // Shadow edges, the gradients go from the edge of the box outwards.
  const QGradientStops edge_stops = DropShadowStops(0.0, 1.0 / kDropShadowSize);
  const int shadow_corner_size = kDropShadowSize + kBorderRadius;
  const auto fill_shadow_edge = [&p, &edge_stops](const QRect &rect, const QPointF &box_edge, const QPointF &outer_edge) {
    QLinearGradient edge_gradient(box_edge, outer_edge);
    edge_gradient.setStops(edge_stops);
    p.fillRect(rect, edge_gradient);
  };
  fill_shadow_edge(QRect(shadow_corner_size, 0, width() - shadow_corner_size * 2, kDropShadowSize), QPointF(0, kDropShadowSize), QPointF(0, 0));
  fill_shadow_edge(QRect(width() - kDropShadowSize, shadow_corner_size, kDropShadowSize, height() - shadow_corner_size * 2), QPointF(width() - kDropShadowSize, 0), QPointF(width(), 0));
  fill_shadow_edge(QRect(shadow_corner_size, height() - kDropShadowSize, width() - shadow_corner_size * 2, kDropShadowSize), QPointF(0, height() - kDropShadowSize), QPointF(0, height()));
  fill_shadow_edge(QRect(0, shadow_corner_size, kDropShadowSize, height() - shadow_corner_size * 2), QPointF(kDropShadowSize, 0), QPointF(0, 0));

  // Shadow corners, the gradients go around the rounded corners of the box, from the edge of the box outwards.
  // The gradient starts at the center of the rounded corner, and the shadow starts at the radius of the corner, a focal radius would be emulated with an image on paint engines other than the raster engine.
  // The shadow starts half a pixel inside the radius, like in the images of the corners it was drawn with before.
  const QGradientStops corner_stops = DropShadowStops((kBorderRadius - 0.5) / shadow_corner_size, 1.0 / shadow_corner_size);
  const QList<QPoint> corner_centers = QList<QPoint>()
    << QPoint(shadow_corner_size, shadow_corner_size)
    << QPoint(width() - shadow_corner_size, shadow_corner_size)
    << QPoint(width() - shadow_corner_size, height() - shadow_corner_size)
    << QPoint(shadow_corner_size, height() - shadow_corner_size);
  for (const QPoint &corner_center : corner_centers) {
    const QRect corner_rect(corner_center.x() < width() / 2 ? 0 : corner_center.x(), corner_center.y() < height() / 2 ? 0 : corner_center.y(), shadow_corner_size, shadow_corner_size);
    QPainterPath corner_path;
    corner_path.addRect(corner_rect);
    QPainterPath box_corner_path;
    box_corner_path.addEllipse(QPointF(corner_center), kBorderRadius, kBorderRadius);
    QRadialGradient corner_gradient(QPointF(corner_center), shadow_corner_size);
    corner_gradient.setStops(corner_stops);
    p.fillPath(corner_path.subtracted(box_corner_path), corner_gradient);
  }

  // Box background
  const QColor box_color = BoxColor();
  p.setBrush(box_color);
  p.setPen(QPen());
  p.setOpacity(background_opacity_);
  p.drawRoundedRect(box, kBorderRadius, kBorderRadius);

  // Background pattern
  QPainterPath background_path;
  background_path.addRoundedRect(box, kBorderRadius, kBorderRadius);
  p.setClipPath(background_path);
  p.setOpacity(1.0);
  // The pattern has no device pixels, scale it smoothly on high DPI screens.
  p.setRenderHint(QPainter::SmoothPixmapTransform);
  p.drawPixmap(box.right() - background_.width(), box.bottom() - background_.height(), background_);
  p.setRenderHint(QPainter::SmoothPixmapTransform, false);
  p.setClipping(false);

  // Gradient overlay
  // A light gradient makes light text hard to read, so with the color of the album cover it's dark when the text is lighter than the box.
  const bool album_cover_color = background_album_cover_color_ && album_cover_color_.isValid();
  const bool dark_gradient = album_cover_color && Utilities::ColorContrast(foreground_color_, Qt::black) > Utilities::ColorContrast(box_color, Qt::black);
  const int gradient_color = dark_gradient ? 0 : 255;
  QLinearGradient gradient(0, 0, 0, height());
  gradient.setColorAt(0, QColor(gradient_color, gradient_color, gradient_color, kGradientTopAlpha));
  gradient.setColorAt(1, QColor(gradient_color, gradient_color, gradient_color, kGradientBottomAlpha));
  p.setBrush(gradient);
  p.drawRoundedRect(box, kBorderRadius, kBorderRadius);

  // Box border
  p.setBrush(QBrush());
  p.setPen(QPen(box_color.darker(150), 2));
  p.drawRoundedRect(box, kBorderRadius, kBorderRadius);

}

void OSDPretty::SetMessage(const QString &summary, const QString &message, const QImage &image) {

  image_ = image;
  UpdateIcon();

  ui_->summary->setText(summary);
  ui_->message->setText(message);

  if (isVisible()) Reposition();

}

void OSDPretty::UpdateIcon() {

  if (image_.isNull()) {
    ui_->icon->clear();
    ui_->icon->hide();
    return;
  }

  const qreal device_pixel_ratio = devicePixelRatioF();
  QImage scaled_image = image_.scaled(static_cast<int>(kMaxIconSize * device_pixel_ratio), static_cast<int>(kMaxIconSize * device_pixel_ratio), Qt::KeepAspectRatio, Qt::SmoothTransformation);
  scaled_image.setDevicePixelRatio(device_pixel_ratio);
  ui_->icon->setPixmap(QPixmap::fromImage(scaled_image));
  ui_->icon->show();

}

bool OSDPretty::event(QEvent *e) {

  // The image is scaled again when the OSD is moved to a screen with another device pixel ratio, the hidden OSD is only moved to the screen it is shown on after the message was set.
  switch (e->type()) {
    case QEvent::ScreenChangeInternal:
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    case QEvent::DevicePixelRatioChange:
#endif
      if (!image_.isNull() && !qFuzzyCompare(ui_->icon->pixmap().devicePixelRatio(), devicePixelRatioF())) {
        UpdateIcon();
      }
      break;
    default:
      break;
  }

  return QWidget::event(e);

}

// Set the desired message and then show the OSD
void OSDPretty::ShowMessage(const QString &summary, const QString &message, const QImage &image) {

  SetMessage(summary, message, image);

  // The OSD is still visible while it fades out, but it is being hidden, so it is shown again like a hidden OSD.
  const bool fading_out = fader_->state() == QTimeLine::Running && fader_->direction() == QTimeLine::Backward;

  if (isVisible() && mode_ == Mode::Popup && !fading_out) {
    // The OSD is already visible, toggle or restart the timer
    if (toggle_mode()) {
      set_toggle_mode(false);
      // If timeout is disabled, timer hadn't been started
      if (!disable_duration()) {
        timeout_->stop();
      }
      hide();
    }
    else {
      if (!disable_duration()) {
        timeout_->start(popup_duration_);  // Restart the timer
      }
    }
  }
  else {
    if (toggle_mode()) {
      set_toggle_mode(false);
    }
    if (fading_out) {
      // Fade in again from the current opacity, the timeout is started in FaderFinished.
      fader_->setDirection(QTimeLine::Forward);
    }
    else {
      // The OSD is not visible, show it
      show();
    }
  }

}

// Only a visible OSD is faded out, otherwise the next message is taken for a message during the fade-out, and the hidden OSD is not shown.
void OSDPretty::setVisible(bool visible) {

  // Stop the timeout when the OSD is hidden, also when it's clicked before the timeout, otherwise the timeout can fade out the next message while it fades in.
  if (!visible) {
    timeout_->stop();
  }

  if (!visible && isVisible() && fading_enabled_ && fader_->direction() == QTimeLine::Forward) {
    fader_->setDirection(QTimeLine::Backward);
    fader_->start();
  }
  else {
    // Hiding the OSD again while it fades out hides it at once, stop the fade-out so it isn't taken for a visible OSD fading out.
    if (!visible) {
      fader_->stop();
    }
#ifdef HAVE_LAYERSHELLQT
    const bool was_visible = isVisible();
#endif
    QWidget::setVisible(visible);
#ifdef HAVE_LAYERSHELLQT
    // KWin keeps the buffers of a hidden layer shell surface until it renders again, which it doesn't while the screen is off.
    // Qt's Wayland backing store waits without a timeout when all its buffers are in use by the compositor, so showing and fading the OSD several times while the screen is off blocks the main thread until the screen is turned on.
    // Create the platform window and its backing store again when the OSD is hidden, so it gets new buffers the next time it is shown.
    // It's done after returning to the event loop, since the OSD can be hidden in one of its own mouse events, and Qt still uses the window after the event.
    if (was_visible && !visible && layer_shell_window_ && !recreate_platform_window_queued_) {
      recreate_platform_window_queued_ = true;
      QMetaObject::invokeMethod(this, &OSDPretty::RecreateHiddenPlatformWindow, Qt::QueuedConnection);
    }
#endif
  }

}

void OSDPretty::FaderFinished() {

  if (fader_->direction() == QTimeLine::Backward) {
    hide();
  }
  else if (mode_ == Mode::Popup && !disable_duration()) {
    timeout_->start(popup_duration_);
  }

}

void OSDPretty::FaderValueChanged(const qreal value) {
  SetOpacity(value);
}

// The OSD is made more transparent while the mouse is over it, also while it fades, so the opacity is kept for when the mouse leaves it.
void OSDPretty::SetOpacity(const qreal opacity) {

  opacity_ = opacity;
  const qreal shown_opacity = hovered_ ? opacity * kHoverOpacity : opacity;

#ifdef HAVE_LAYERSHELLQT
  // Window opacity is not supported on Wayland, so draw the OSD and its children with the opacity instead.
  if (opacity_effect_) {
    opacity_effect_->setOpacity(shown_opacity);
    opacity_effect_->setEnabled(shown_opacity < 1.0);
    return;
  }
#endif

  setWindowOpacity(shown_opacity);

}

void OSDPretty::UpdateMaximumSize() {

  // Get the resolution of the screen the OSD is shown on
  QScreen *screen = popup_screen_ ? popup_screen_.data() : current_screen();
  if (!screen) return;

  const QRect resolution = screen->availableGeometry();
  // Leave space for the icon, the maximum width can't be less than the minimum width of the summary, on a narrow screen, like with a large scale factor.
  const int label_maximum_width = std::max(ui_->summary->minimumWidth(), resolution.width() - kIconSpace);
  ui_->summary->setMaximumWidth(label_maximum_width);
  ui_->message->setMaximumWidth(label_maximum_width);
  // Set maximum size for the OSD, a little margin here too
  setMaximumSize(resolution.width() - kScreenMargin, resolution.height() - kScreenMargin);

}

void OSDPretty::Reposition() {

  // The screen was deleted without being removed, use the configured screen if it's available, otherwise another screen.
  if (!popup_screen_) {
    QScreen *configured_screen = ScreenByName(popup_screen_name_);
    popup_screen_ = configured_screen ? configured_screen : current_screen();
    UpdateMaximumSize();
  }

  // Make the OSD the proper size
  layout()->activate();
  resize(sizeHint());

  // Work out where to place the OSD.  -1 for x or y means "on the right or bottom edge".
  if (popup_screen_) {

    const QRect geometry = PopupGeometry(popup_screen_);

    // The position is relative to the screen, screens left of or above the primary screen have negative coordinates.
    const QPoint pos(popup_pos_.x() < 0 ? geometry.width() - width() : popup_pos_.x(), popup_pos_.y() < 0 ? geometry.height() - height() : popup_pos_.y());
    const QPoint screen_pos = KeepOnScreen(geometry, pos);
#ifdef HAVE_LAYERSHELLQT
    if (layer_shell_window_) {
      SetLayerShellPosition(popup_screen_, screen_pos, popup_pos_.x() < 0, popup_pos_.y() < 0);
    }
    else
#endif
    {
      move(geometry.topLeft() + screen_pos);
    }
  }

  const bool transparency_available = IsTransparencyAvailable();
  if (transparency_available) {
    clearMask();
  }

#ifndef Q_OS_WIN32
  // The mask is only needed without a compositing window manager, then it is set as XShape mask.
  if (transparency_available) return;
#endif

  // Create a mask for the actual area of the OSD
  QBitmap mask(size());
  mask.clear();

  QPainter p(&mask);
  p.setBrush(Qt::color1);
  p.drawRoundedRect(BoxBorder().adjusted(-1, -1, 0, 0), kBorderRadius, kBorderRadius);
  p.end();

  if (!transparency_available) {
    setMask(mask);
  }

  // On windows, enable blurbehind on the masked area
#ifdef Q_OS_WIN32
  Utilities::enableBlurBehindWindow(windowHandle(), QRegion(mask));
#endif

}

void OSDPretty::enterEvent(QEnterEvent *e) {

  Q_UNUSED(e)

  if (mode_ == Mode::Popup) {
    hovered_ = true;
    SetOpacity(opacity_);
  }

}

void OSDPretty::leaveEvent(QEvent *e) {

  Q_UNUSED(e)

  hovered_ = false;
  SetOpacity(opacity_);

}

void OSDPretty::mousePressEvent(QMouseEvent *e) {

  if (mode_ == Mode::Popup) {
    hide();
  }
  else {
#ifdef HAVE_LAYERSHELLQT
    // The global mouse position is not known for a layer shell surface, so drag by the position in the OSD.
    if (layer_shell_window_) {
      original_window_pos_ = layer_shell_pos_;
      drag_start_pos_ = e->position().toPoint();
      layer_shell_dragging_ = true;
      return;
    }
#endif
    original_window_pos_ = pos();
    drag_start_pos_ = e->globalPosition().toPoint();
  }

}

void OSDPretty::mouseMoveEvent(QMouseEvent *e) {

#ifdef HAVE_LAYERSHELLQT
  if (mode_ == Mode::Draggable && layer_shell_window_) {
    if (!layer_shell_dragging_) return;
    // The mouse position is relative to the position of the surface which was last committed, not to a position or screen which is not committed yet.
    QScreen *screen = popup_screen_ ? popup_screen_.data() : current_screen();
    if (!screen) return;
    QScreen *committed_screen = layer_shell_committed_screen_ ? layer_shell_committed_screen_.data() : screen;
    const QPoint global_pos = PopupGeometry(committed_screen).topLeft() + layer_shell_committed_pos_ + e->position().toPoint();

    QScreen *new_screen = QGuiApplication::screenAt(global_pos);
    if (new_screen && new_screen != screen) {
      SetDragScreen(new_screen);
    }
    else {
      new_screen = screen;
    }

    const QRect geometry = PopupGeometry(new_screen);
    const QPoint new_pos = SnapToCenter(geometry, KeepOnScreen(geometry, global_pos - drag_start_pos_ - geometry.topLeft()));

    if (new_screen == screen) {
      SetLayerShellPosition(screen, new_pos, false, false);
    }
    else {
      // The surface is created again on the other screen, and the mouse positions the compositor sends for it after this depend on the compositor, so end the drag here.
      // The OSD is shown under the mouse on the other screen, where it can be dragged further.
      // Save the position like when the drag ends, at the edges as -1, so it doesn't depend on the size of the preview.
      // The surface is created again after returning to the event loop, since Qt still uses the window after this mouse event.
      layer_shell_dragging_ = false;
      popup_pos_ = LayerShellPopupPos(geometry, new_pos);
      QMetaObject::invokeMethod(this, [this]() {
        if (isVisible() && layer_shell_window_) {
          RecreateLayerShellSurface();
        }
      }, Qt::QueuedConnection);
      Q_EMIT PositionChanged();
    }
    return;
  }
#endif

  if (mode_ == Mode::Draggable) {
    const QPoint delta = e->globalPosition().toPoint() - drag_start_pos_;

    QScreen *screen = current_screen(e->globalPosition().toPoint());
    if (!screen) return;

    if (screen != popup_screen_) {
      SetDragScreen(screen);
    }

    const QRect geometry = PopupGeometry(screen);
    const QPoint new_pos = SnapToCenter(geometry, KeepOnScreen(geometry, original_window_pos_ + delta - geometry.topLeft()));
    move(geometry.topLeft() + new_pos);
  }

}

void OSDPretty::mouseReleaseEvent(QMouseEvent *e) {

  Q_UNUSED(e)

#ifdef HAVE_LAYERSHELLQT
  if (mode_ == Mode::Draggable && layer_shell_window_) {
    if (!layer_shell_dragging_) return;
    layer_shell_dragging_ = false;
    QScreen *screen = popup_screen_ ? popup_screen_.data() : current_screen();
    if (!screen) return;
    popup_screen_ = screen;
    popup_screen_name_ = screen->name();
    popup_pos_ = LayerShellPopupPos(PopupGeometry(screen), layer_shell_pos_);
    Q_EMIT PositionChanged();
    return;
  }
#endif

  if (current_screen() && mode_ == Mode::Draggable) {
    popup_screen_ = current_screen();
    popup_screen_name_ = current_screen()->name();
    popup_pos_ = current_pos();
    Q_EMIT PositionChanged();
  }

}

QScreen *OSDPretty::ScreenByName(const QString &name) {

  const QList<QScreen*> screens = QGuiApplication::screens();
  for (QScreen *screen : screens) {
    if (screen->name() == name) return screen;
  }

  return nullptr;

}

QScreen *OSDPretty::current_screen(const QPoint pos) const {

  QScreen *screen = QGuiApplication::screenAt(pos);
  if (!screen) screen = QGuiApplication::primaryScreen();

  return screen;

}

// When the user has been moving the popup, use current_screen() and current_pos() to get its current screen and position.
// They return invalid values if the popup is hidden.
QScreen *OSDPretty::current_screen() const { return current_screen(pos()); }

QPoint OSDPretty::current_pos() const {

  if (current_screen()) {
    QRect geometry = current_screen()->availableGeometry();

    int x = pos().x() >= geometry.right() + 1 - width() ? -1 : pos().x() - geometry.left();
    int y = pos().y() >= geometry.bottom() + 1 - height() ? -1 : pos().y() - geometry.top();

    return QPoint(x, y);
  }

  return QPoint(0, 0);

}

void OSDPretty::set_background_color(const QRgb color) {
  background_color_ = color;
  if (isVisible()) update();
}

void OSDPretty::set_background_album_cover_color(const bool background_album_cover_color) {
  background_album_cover_color_ = background_album_cover_color;
  if (isVisible()) update();
}

void OSDPretty::set_album_cover_color(const QColor &color) {
  album_cover_color_ = color;
  if (isVisible() && background_album_cover_color_) update();
}

void OSDPretty::set_background_opacity(const qreal opacity) {
  background_opacity_ = opacity;
  if (isVisible()) update();
}

// Overwritten when ReloadSettings() is called.
void OSDPretty::set_foreground_color(const QRgb color) {

  foreground_color_ = QColor(color);

  QPalette p;
  p.setColor(QPalette::WindowText, foreground_color_);

  ui_->summary->setPalette(p);
  ui_->message->setPalette(p);

  // The color of the album cover depends on the color of the text.
  if (isVisible()) update();

}

// Popup duration in milliseconds.  Only used in Mode::Popup.
void OSDPretty::set_popup_duration(const int msec) {
  popup_duration_ = std::chrono::milliseconds(msec);
}

void OSDPretty::set_font(const QFont &font) {

  font_ = font;

  // Update the UI
  ui_->summary->setFont(font);
  ui_->message->setFont(font);

  // Resize and reposition the OSD for the font if it's shown, a hidden OSD is resized and repositioned when it's shown.
  if (isVisible()) Reposition();

}
