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

#include "config.h"

#include "gtest_include.h"

#include <QCoreApplication>
#include <QWidget>
#include <QString>
#include <QIcon>
#include <QImage>
#include <QPixmap>
#include <QPixmapCache>
#include <QPaintDevice>
#include <QPaintEngine>
#include <QList>
#include <QSize>
#include <QRectF>
#include <QPointF>
#include <QPainterPath>
#include <QSet>
#include <QRgb>
#include <QColor>
#include <QScopeGuard>
#include <QMenu>
#include <QContextMenuEvent>
#include <QMouseEvent>
#include <QObject>
#include <QEvent>
#include <QTest>

#include "core/stylehelper.h"
#include "widgets/fancytabwidget.h"
#include "widgets/fancytabbar.h"

#include "devicepixels.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// A paint engine which keeps the pixmaps drawn with it, and draws nothing else.
class PixmapRecordingPaintEngine : public QPaintEngine {
 public:
  PixmapRecordingPaintEngine() : QPaintEngine(QPaintEngine::AllFeatures) {}

  bool begin(QPaintDevice *paint_device) override {

    Q_UNUSED(paint_device)
    return true;

  }

  bool end() override { return true; }

  void updateState(const QPaintEngineState &engine_state) override { Q_UNUSED(engine_state) }

  void drawPixmap(const QRectF &rect, const QPixmap &pixmap, const QRectF &source_rect) override {

    Q_UNUSED(rect)
    Q_UNUSED(source_rect)
    pixmaps_ << pixmap;

  }

  void drawPath(const QPainterPath &path) override { Q_UNUSED(path) }

  void drawPolygon(const QPointF *points, const int point_count, const PolygonDrawMode mode) override {

    Q_UNUSED(points)
    Q_UNUSED(point_count)
    Q_UNUSED(mode)

  }

  Type type() const override { return QPaintEngine::User; }

  QList<QPixmap> pixmaps() const { return pixmaps_; }

 private:
  QList<QPixmap> pixmaps_;
};

// A paint device for rendering a widget, to see which pixmaps the widget draws.
class PixmapRecordingPaintDevice : public QPaintDevice {
 public:
  explicit PixmapRecordingPaintDevice(const QSize size) : size_(size) {}

  QPaintEngine *paintEngine() const override { return &paint_engine_; }

  QList<QPixmap> pixmaps() const { return paint_engine_.pixmaps(); }

 protected:
  int metric(const PaintDeviceMetric paint_device_metric) const override {

    switch (paint_device_metric) {
      case PdmWidth:
        return size_.width();
      case PdmHeight:
        return size_.height();
      case PdmWidthMM:
        return size_.width() * 254 / 960;
      case PdmHeightMM:
        return size_.height() * 254 / 960;
      case PdmDepth:
        return 32;
      case PdmDpiX:
      case PdmDpiY:
      case PdmPhysicalDpiX:
      case PdmPhysicalDpiY:
        return 96;
      case PdmDevicePixelRatio:
      case PdmDevicePixelRatioScaled:
      case PdmNumColors:
        return QPaintDevice::metric(paint_device_metric);
      default:
        return 0;
    }

  }

 private:
  QSize size_;
  mutable PixmapRecordingPaintEngine paint_engine_;
};

// Returns the number of different colors in a column of the image, between the rows.
qsizetype ColorsInColumn(const QImage &image, const int x, const int top, const int bottom) {

  QSet<QRgb> colors;
  for (int y = top; y <= bottom; ++y) {
    colors.insert(image.pixel(x, y));
  }

  return colors.count();

}

// Returns true when the menu of the tab widget is shown after the context menu event at the position, and closes the menu.
bool ContextMenuShown(FancyTabWidget *tabs, const QPoint &pos) {

  // The constructor with the reason is deprecated since Qt 6.13, where the constructor without it was added.
#if QT_VERSION >= QT_VERSION_CHECK(6, 13, 0)
  QContextMenuEvent e(pos, tabs->mapToGlobal(pos));
#else
  QContextMenuEvent e(QContextMenuEvent::Mouse, pos, tabs->mapToGlobal(pos));
#endif
  QCoreApplication::sendEvent(tabs, &e);

  QMenu *menu = tabs->findChild<QMenu*>();
  const bool shown = menu && menu->isVisible();
  if (menu) menu->hide();

  return shown;

}

// Counts the paint events of a widget.
class PaintCounter : public QObject {
 public:
  explicit PaintCounter(QWidget *widget) : QObject(widget), count_(0) { widget->installEventFilter(this); }
  int count() const { return count_; }
  bool eventFilter(QObject *object, QEvent *event) override {
    if (event->type() == QEvent::Paint) ++count_;
    return QObject::eventFilter(object, event);
  }

 private:
  int count_;
};

// Moves the mouse to the position in the widget, and returns the number of times the widget was painted after it.
int PaintsAfterMouseMove(QWidget *widget, PaintCounter *paint_counter, const QPoint pos) {

  // Paint what's pending first.
  QTest::qWait(20);
  const int count = paint_counter->count();
  QMouseEvent move_event(QEvent::MouseMove, pos, widget->mapToGlobal(pos), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
  QCoreApplication::sendEvent(widget, &move_event);
  QTest::qWait(20);
  return paint_counter->count() - count;

}

}  // namespace

// Regression test: the area of the tab bar for the context menu was moved by the position of the tab widget in its parent, so the menu was not shown for the tab bar, and shown next to it.
TEST(FancyTabWidgetTest, ContextMenuShownForTabBar) {

  QWidget window;
  window.resize(700, 600);
  FancyTabWidget *tabs = new FancyTabWidget(&window);
  QWidget *view = new QWidget;
  tabs->AddTab(view, u"collection"_s, QIcon(), u"Collection"_s);
  ASSERT_TRUE(tabs->EnableTab(view));
  tabs->SetMode(FancyTabWidget::Mode::LargeSidebar);
  tabs->setGeometry(10, 10, 600, 500);
  window.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&window));

  const QRect tab_bar_geometry = tabs->tabBar()->geometry();
  ASSERT_GT(tab_bar_geometry.width(), 10);
  ASSERT_GT(tab_bar_geometry.height(), 10);

  // On the tab bar.
  EXPECT_TRUE(ContextMenuShown(tabs, tab_bar_geometry.topLeft() + QPoint(5, 5)));
  EXPECT_TRUE(ContextMenuShown(tabs, tab_bar_geometry.bottomRight() - QPoint(5, 5)));
  // Next to the tab bar, on the view.
  EXPECT_FALSE(ContextMenuShown(tabs, QPoint(tab_bar_geometry.right() + 10, tab_bar_geometry.top() + 10)));

}

// Regression test: the background graphics of the sidebar was only drawn in its own width, so the sidebar with labels, which is wider, had no background graphics on the right side.
TEST(FancyTabWidgetTest, BackgroundPixmapFillsWideSidebar) {

  QPixmapCache::clear();

  const QPixmap background_pixmap(u":/pictures/sidebar-background.png"_s);
  ASSERT_FALSE(background_pixmap.isNull());

  FancyTabWidget tabs;
  tabs.SetBackgroundPixmap(background_pixmap);
  // A long label makes the sidebar wider than the background graphics.
  // Add the tab like the main window does, the label is taken from the tab data, which InsertTab() with a label doesn't set.
  QWidget *view = new QWidget;
  tabs.AddTab(view, u"smartplaylists"_s, QIcon(), u"Intelligente Wiedergabelisten"_s);
  ASSERT_TRUE(tabs.EnableTab(view));
  tabs.SetMode(FancyTabWidget::Mode::LargeSidebar);
  tabs.resize(600, 600);

  // Show the widget, so the sidebar is laid out with the width of the label, otherwise it has the default width of the tab bar.
  tabs.show();
  QCoreApplication::processEvents();

  const QImage image = tabs.grab().toImage();
  const int sidebar_width = tabs.tabBar()->width();
  ASSERT_GT(sidebar_width, background_pixmap.width() + 10);

  // The image is in device pixels, the widget coordinates are in logical pixels.
  const qreal device_pixel_ratio = image.devicePixelRatio();
  const auto column = [device_pixel_ratio](const int x) { return static_cast<int>(x * device_pixel_ratio); };

  // Below the tab, only the background is drawn, the gradient is horizontal, so a column without the graphics has one color.
  const int top = image.height() / 2;
  const int bottom = image.height() - 1;
  EXPECT_GT(ColorsInColumn(image, column(background_pixmap.width() / 2), top, bottom), 1);
  EXPECT_GT(ColorsInColumn(image, column(background_pixmap.width() + 5), top, bottom), 1);
  EXPECT_GT(ColorsInColumn(image, column(sidebar_width - 5), top, bottom), 1);

}

// Regression test: the cached background of the sidebar was kept when the base color of StyleHelper changed with the palette, so with a custom background color, which doesn't change with the palette, the sidebar kept the old border and shadow.
TEST(FancyTabWidgetTest, BackgroundDrawnAgainWhenBaseColorChanges) {

  QPixmapCache::clear();
  // The base color is restored also when the test returns early.
  const QScopeGuard restore_base_color([requested_base_color = StyleHelper::requestedBaseColor()]() { StyleHelper::setBaseColor(requested_base_color); });
  StyleHelper::setBaseColor(QColor(0x30, 0x60, 0xC0));

  FancyTabWidget tabs;
  QWidget *view = new QWidget;
  tabs.AddTab(view, u"collection"_s, QIcon(), u"Collection"_s);
  ASSERT_TRUE(tabs.EnableTab(view));
  tabs.SetMode(FancyTabWidget::Mode::LargeSidebar);
  tabs.resize(600, 600);
  tabs.show();
  QCoreApplication::processEvents();

  // The border is drawn in the last column of the sidebar, below the tab only the background is drawn.
  const auto border_color = [&tabs]() {
    const QImage image = tabs.grab().toImage();
    const int x = static_cast<int>((tabs.tabBar()->width() - 1) * image.devicePixelRatio());
    return QColor(image.pixel(x, image.height() - 2));
  };

  EXPECT_EQ(StyleHelper::borderColor().rgb(), border_color().rgb());

  // The background color of the sidebar is kept, like a custom background color, only the base color changes.
  StyleHelper::setBaseColor(QColor(0xC0, 0x40, 0x30));
  EXPECT_EQ(StyleHelper::borderColor().rgb(), border_color().rgb());

}

TEST(FancyTabWidgetTest, RemoveTabRemovesShownTab) {

  FancyTabWidget tabs;
  QWidget *view1 = new QWidget;
  QWidget *view2 = new QWidget;
  tabs.AddTab(view1, u"view1"_s, QIcon(), u"View 1"_s);
  tabs.AddTab(view2, u"view2"_s, QIcon(), u"View 2"_s);
  ASSERT_TRUE(tabs.EnableTab(view1));
  ASSERT_TRUE(tabs.EnableTab(view2));
  ASSERT_EQ(tabs.count(), 2);

  EXPECT_TRUE(tabs.RemoveTab(view1));
  EXPECT_EQ(tabs.count(), 1);
  EXPECT_EQ(tabs.IndexOfTab(view1), -1);
  EXPECT_EQ(tabs.IndexOfTab(view2), 0);

  // The widget is not deleted, it's taken out of the tab widget.
  EXPECT_EQ(view1->parent(), nullptr);
  delete view1;

  // The tab is removed, so it can't be enabled or removed again.
  QWidget *view3 = new QWidget;
  EXPECT_FALSE(tabs.EnableTab(view3));
  EXPECT_FALSE(tabs.RemoveTab(view3));
  delete view3;

}

TEST(FancyTabWidgetTest, RemoveTabRemovesHiddenTab) {

  FancyTabWidget tabs;
  QWidget *view = new QWidget;
  tabs.AddTab(view, u"view"_s, QIcon(), u"View"_s);
  ASSERT_TRUE(tabs.EnableTab(view));
  ASSERT_TRUE(tabs.DisableTab(view));
  ASSERT_EQ(tabs.count(), 0);

  EXPECT_TRUE(tabs.RemoveTab(view));
  EXPECT_EQ(view->parent(), nullptr);
  EXPECT_FALSE(tabs.EnableTab(view));
  EXPECT_EQ(tabs.count(), 0);
  delete view;

}

TEST(FancyTabWidgetTest, AddTabAfterRemoveTabAddsTabAgain) {

  FancyTabWidget tabs;
  QWidget *view = new QWidget;
  tabs.AddTab(view, u"view"_s, QIcon(), u"View"_s);
  ASSERT_TRUE(tabs.EnableTab(view));
  ASSERT_TRUE(tabs.RemoveTab(view));
  delete view;

  // A new view for the same tab, like when a streaming service is enabled again.
  QWidget *new_view = new QWidget;
  tabs.AddTab(new_view, u"view"_s, QIcon(), u"View"_s);
  EXPECT_TRUE(tabs.EnableTab(new_view));
  EXPECT_EQ(tabs.count(), 1);
  EXPECT_EQ(tabs.IndexOfTab(new_view), 0);

}

// Regression test: the background of the sidebar was drawn on a pixmap without device pixels, so it was scaled up on high DPI screens.
TEST(FancyTabWidgetTest, BackgroundIsDrawnWithDevicePixels) {

  QPixmapCache::clear();

  FancyTabWidget tabs;
  // The color and the gradient of the background are loaded from the settings.
  tabs.ReloadSettings();
  QWidget *view = new QWidget;
  tabs.AddTab(view, u"collection"_s, QIcon(), u"Collection"_s);
  ASSERT_TRUE(tabs.EnableTab(view));
  tabs.SetMode(FancyTabWidget::Mode::LargeSidebar);
  tabs.resize(600, 600);
  tabs.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&tabs));
  const int device_pixel_ratio = WholeDevicePixelRatio(tabs);
  if (device_pixel_ratio == 0) GTEST_SKIP() << "Needs a whole device pixel ratio above 1, like with QT_SCALE_FACTOR=2.";

  // The background is drawn as one pixmap as large as the sidebar.
  // Check the pixmap itself, since a pixmap without device pixels can be scaled up smoothly, so a gradient on it looks almost the same as one drawn with device pixels.
  PixmapRecordingPaintDevice paint_device(tabs.size());
  tabs.render(&paint_device);
  const QSize background_size(tabs.tabBar()->width(), tabs.height());
  qsizetype backgrounds = 0;
  const QList<QPixmap> pixmaps = paint_device.pixmaps();
  for (const QPixmap &pixmap : pixmaps) {
    if (pixmap.deviceIndependentSize().toSize() != background_size) continue;
    ++backgrounds;
    EXPECT_EQ(device_pixel_ratio, pixmap.devicePixelRatio());
    EXPECT_EQ(background_size * device_pixel_ratio, pixmap.size());
  }
  EXPECT_EQ(1, backgrounds);

}

// Regression test: with the gradient, the light and the dark lines at the sides of the sidebar were drawn twice, so they were stronger than without the gradient.
TEST(FancyTabWidgetTest, SideLinesOfGradientDrawnOnce) {

  QPixmapCache::clear();
  // The gradient is derived from the base color, which is restored also when the test returns early.
  const QScopeGuard restore_base_color([requested_base_color = StyleHelper::requestedBaseColor()]() { StyleHelper::setBaseColor(requested_base_color); });
  StyleHelper::setBaseColor(QColor(StyleHelper::DEFAULT_BASE_COLOR));

  FancyTabWidget tabs;
  // The gradient is used by default.
  tabs.ReloadSettings();
  QWidget *view = new QWidget;
  tabs.AddTab(view, u"collection"_s, QIcon(), u"Collection"_s);
  ASSERT_TRUE(tabs.EnableTab(view));
  tabs.SetMode(FancyTabWidget::Mode::LargeSidebar);
  tabs.resize(600, 600);
  tabs.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&tabs));

  // At the left side, the gradient has the darkened shadow color, with the dark line drawn once over it.
  const QColor gradient_color = StyleHelper::shadowColor(false).darker(109);
  constexpr int kDarkLineAlpha = 90;
  const auto darkened = [](const int channel) { return channel * (255 - kDarkLineAlpha) / 255; };

  // Below the tab, only the background is drawn.
  const QImage image = tabs.grab().toImage();
  const QColor color = image.pixelColor(0, image.height() - 2);
  EXPECT_NEAR(darkened(gradient_color.red()), color.red(), 4);
  EXPECT_NEAR(darkened(gradient_color.green()), color.green(), 4);
  EXPECT_NEAR(darkened(gradient_color.blue()), color.blue(), 4);

}

// Regression test: the tab bar was painted again each time the mouse moved over a tab, also when it was the same tab.
TEST(FancyTabWidgetTest, TabBarPaintedWhenHoveredTabChanges) {

  FancyTabWidget tabs;
  QWidget *collection_view = new QWidget;
  tabs.AddTab(collection_view, u"collection"_s, QIcon(), u"Collection"_s);
  ASSERT_TRUE(tabs.EnableTab(collection_view));
  QWidget *files_view = new QWidget;
  tabs.AddTab(files_view, u"files"_s, QIcon(), u"Files"_s);
  ASSERT_TRUE(tabs.EnableTab(files_view));
  tabs.SetMode(FancyTabWidget::Mode::LargeSidebar);
  tabs.resize(600, 600);
  tabs.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&tabs));

  QTabBar *tab_bar = tabs.tabBar();
  ASSERT_EQ(2, tab_bar->count());
  PaintCounter paint_counter(tab_bar);

  // The mouse moves onto the first tab.
  EXPECT_GT(PaintsAfterMouseMove(tab_bar, &paint_counter, tab_bar->tabRect(0).center()), 0);

  // The mouse moves within the same tab.
  EXPECT_EQ(0, PaintsAfterMouseMove(tab_bar, &paint_counter, tab_bar->tabRect(0).center() + QPoint(1, 1)));

  // The mouse moves onto the second tab.
  EXPECT_GT(PaintsAfterMouseMove(tab_bar, &paint_counter, tab_bar->tabRect(1).center()), 0);

  // The mouse moves within the second tab.
  EXPECT_EQ(0, PaintsAfterMouseMove(tab_bar, &paint_counter, tab_bar->tabRect(1).center() + QPoint(1, 1)));

}

// Regression test: the icon sizes were loaded again with the small icon size for the sidebar with only icons, which uses the large icon size, like when the settings were saved.
TEST(FancyTabWidgetTest, IconsSidebarKeepsLargeIconSizeWhenSettingsReloaded) {

#ifdef Q_OS_MACOS
  GTEST_SKIP() << "The icon size is not set on macOS.";
#endif

  FancyTabWidget tabs;
  tabs.ReloadSettings();
  ASSERT_NE(tabs.iconsize_largesidebar(), tabs.iconsize_smallsidebar());
  tabs.SetMode(FancyTabWidget::Mode::IconsSidebar);
  EXPECT_EQ(QSize(tabs.iconsize_largesidebar(), tabs.iconsize_largesidebar()), tabs.iconSize());

  tabs.ReloadSettings();
  EXPECT_EQ(QSize(tabs.iconsize_largesidebar(), tabs.iconsize_largesidebar()), tabs.iconSize());

}

// Regression test: a mode which isn't one of the modes, like from the settings, was used, so the tab widget had no layout for it.
TEST(FancyTabWidgetTest, UnknownModeUsesLargeSidebar) {

  FancyTabWidget tabs;
  tabs.SetMode(static_cast<FancyTabWidget::Mode>(99));
  EXPECT_EQ(FancyTabWidget::Mode::LargeSidebar, tabs.mode());

}
