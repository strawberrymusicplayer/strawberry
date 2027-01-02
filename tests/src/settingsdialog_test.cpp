/*
 * Strawberry Music Player
 * Copyright 2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <memory>

#include <gst/gst.h>

#include <QAbstractButton>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QEvent>
#include <QListWidget>
#include <QMainWindow>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QStackedWidget>
#include <QString>
#include <QStringList>
#include <QTest>
#include <QThreadPool>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QWidget>

#include "includes/shared_ptr.h"
#include "core/appearance.h"
#include "core/memorydatabase.h"
#include "core/player.h"
#include "core/taskmanager.h"
#include "core/urlhandlers.h"
#include "collection/collectionmanager.h"
#include "constants/globalshortcutssettings.h"
#include "covermanager/albumcoverloader.h"
#include "covermanager/coverproviders.h"
#include "engine/audiodevicelisters.h"
#ifdef HAVE_GLOBALSHORTCUTS
#  include "globalshortcuts/globalshortcutsmanager.h"
#endif
#include "lyrics/lyricsproviders.h"
#include "lyrics/lyricsprovider.h"
#include "lyrics/lyricssearchrequest.h"
#include "network/networkaccessmanager.h"
#include "osd/osdbase.h"
#include "playlist/playlistbackend.h"
#include "playlist/playlistmanager.h"
#include "scrobbler/audioscrobbler.h"
#include "scrobbler/lastfmscrobbler.h"
#include "scrobbler/listenbrainzscrobbler.h"
#include "settings/lyricssettingspage.h"
#include "settings/settings.h"
#include "settings/settingsdialog.h"
#include "streaming/streamingservices.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

// A lyrics provider with a session which is cleared when the settings are reloaded, like when the API credentials were changed.
class SessionLyricsProvider : public LyricsProvider {
 public:
  explicit SessionLyricsProvider(QObject *parent) : LyricsProvider(u"Session"_s, true, true, false, nullptr, parent) {}

  bool authenticated() const override { return authenticated_; }
  void ReloadSettings() override { authenticated_ = false; }

 protected:
  void StartSearch(const int id, const LyricsSearchRequest &request) override {
    Q_UNUSED(id)
    Q_UNUSED(request)
  }

 private:
  bool authenticated_ = true;
};

class SettingsDialogTest : public ::testing::Test {
 protected:
  void SetUp() override {

#if defined(Q_OS_MACOS) || defined(Q_OS_WIN32)
    // The native backend is always used on macOS and Windows, it registers the shortcuts with the system.
    GTEST_SKIP() << "The native global shortcuts backend can't be disabled on this platform.";
#endif

    gst_init(nullptr, nullptr);

    {
      // The shortcuts are not registered with the desktop by the test.
      Settings s;
      s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);
      s.setValue(GlobalShortcutsSettings::kUseKGlobalAccel, false);
      s.setValue(GlobalShortcutsSettings::kUseX11, false);
      s.endGroup();
    }

    const SharedPtr<TaskManager> task_manager = make_shared<TaskManager>();
    const SharedPtr<UrlHandlers> url_handlers = make_shared<UrlHandlers>();
    // The player connects to the playlist manager, which connects to the playlist backend, they are not used otherwise.
    const SharedPtr<PlaylistBackend> playlist_backend = make_shared<PlaylistBackend>(nullptr, nullptr, nullptr);
    const SharedPtr<PlaylistManager> playlist_manager = make_shared<PlaylistManager>(nullptr, nullptr, url_handlers, playlist_backend, nullptr, nullptr);
    const SharedPtr<AudioScrobbler> scrobbler = make_shared<AudioScrobbler>();
    scrobbler->AddService(make_shared<LastFMScrobbler>(scrobbler->settings(), nullptr));
    scrobbler->AddService(make_shared<ListenBrainzScrobbler>(scrobbler->settings(), nullptr));
    osd_ = std::make_unique<OSDBase>(SharedPtr<SystemTrayIconInterface>());
#ifdef HAVE_GLOBALSHORTCUTS
    global_shortcuts_manager_ = std::make_unique<GlobalShortcutsManager>();
#endif
    dialog_ = std::make_unique<SettingsDialog>(make_shared<Player>(task_manager, url_handlers, playlist_manager),
                                               make_shared<AudioDeviceListers>(),
                                               make_shared<CollectionManager>(make_shared<MemoryDatabase>(nullptr), task_manager, nullptr, make_shared<AlbumCoverLoader>(nullptr)),
                                               make_shared<CoverProviders>(),
                                               lyrics_providers_,
                                               scrobbler,
                                               make_shared<StreamingServices>(),
                                               make_shared<NetworkAccessManager>(),
                                               nullptr,
                                               make_shared<Appearance>(),
#ifdef HAVE_GLOBALSHORTCUTS
                                               &*global_shortcuts_manager_,
#endif
                                               &*osd_,
                                               &mainwindow_);

  }

  void TearDown() override {
    dialog_.reset();
    // The collection model loads the songs in the global thread pool.
    QThreadPool::globalInstance()->waitForDone();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
#ifdef HAVE_GLOBALSHORTCUTS
    global_shortcuts_manager_.reset();
#endif
    osd_.reset();
    Settings().remove(QLatin1String(GlobalShortcutsSettings::kSettingsGroup));
  }

  QString CurrentPage() const { return dialog_->findChild<QTreeWidget*>(u"list"_s)->currentItem()->text(0); }

  QMainWindow mainwindow_;
  const SharedPtr<LyricsProviders> lyrics_providers_ = make_shared<LyricsProviders>();
  std::unique_ptr<OSDBase> osd_;
#ifdef HAVE_GLOBALSHORTCUTS
  std::unique_ptr<GlobalShortcutsManager> global_shortcuts_manager_;
#endif
  std::unique_ptr<SettingsDialog> dialog_;
};

// Regression test: when the dialog was open already, but minimized or behind another window, opening it at a page only changed the page, the dialog was not shown.
// The dialog is not minimized with showMinimized(), since that sends another show event to a dialog which is open already with Qt 6.8 to 6.10 (QTBUG-139291).
TEST_F(SettingsDialogTest, OpenAtPageActivatesOpenDialog) {

  mainwindow_.show();

  dialog_->OpenAtPage(SettingsDialog::Page::Collection);
  ASSERT_TRUE(QTest::qWaitForWindowActive(&*dialog_));
  EXPECT_EQ(u"Collection"_s, CurrentPage());

  // A change which isn't saved is kept when the dialog is open already.
  QSpinBox *submit_delay = dialog_->findChild<QSpinBox*>(u"spinbox_submit"_s);
  ASSERT_NE(nullptr, submit_delay);
  const int changed_submit_delay = submit_delay->value() + 1;
  submit_delay->setValue(changed_submit_delay);

  for (const bool minimized : {false, true}) {
    SCOPED_TRACE(minimized);
    if (minimized) dialog_->setWindowState(dialog_->windowState() | Qt::WindowMinimized);
    mainwindow_.activateWindow();
    ASSERT_TRUE(QTest::qWaitForWindowActive(&mainwindow_));
    ASSERT_EQ(minimized, dialog_->isMinimized());

    dialog_->OpenAtPage(minimized ? SettingsDialog::Page::Collection : SettingsDialog::Page::Scrobbler);

    EXPECT_FALSE(dialog_->isMinimized());
    EXPECT_TRUE(QTest::qWaitForWindowActive(&*dialog_, 2000));
    EXPECT_EQ(minimized ? u"Collection"_s : u"Scrobbler"_s, CurrentPage());
    EXPECT_EQ(changed_submit_delay, submit_delay->value());
  }

}

// Regression test: the minimum width of the pages didn't include the vertical scroll bar, so the right side of the widest page was cut off when the dialog was too low to show the whole page.
TEST_F(SettingsDialogTest, PagesFitBesideScrollBarWithMinimumSize) {

  mainwindow_.show();
  dialog_->OpenAtPage(SettingsDialog::Page::Behaviour);
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&*dialog_));
  dialog_->resize(dialog_->minimumSizeHint());

  QTreeWidget *list = dialog_->findChild<QTreeWidget*>(u"list"_s);
  QStackedWidget *stacked_widget = dialog_->findChild<QStackedWidget*>(u"stacked_widget"_s);
  ASSERT_NE(nullptr, list);
  ASSERT_NE(nullptr, stacked_widget);

  int pages_with_scrollbar = 0;
  for (int i = 0; i < list->topLevelItemCount(); ++i) {
    const QTreeWidgetItem *category = list->topLevelItem(i);
    for (int j = 0; j < category->childCount(); ++j) {
      list->setCurrentItem(category->child(j));
      QCoreApplication::processEvents();
      const QScrollArea *scroll_area = qobject_cast<QScrollArea*>(stacked_widget->currentWidget());
      ASSERT_NE(nullptr, scroll_area);
      if (scroll_area->verticalScrollBar()->isVisible()) ++pages_with_scrollbar;
      EXPECT_LE(scroll_area->widget()->width(), scroll_area->viewport()->width()) << CurrentPage().toStdString();
    }
  }
  EXPECT_GT(pages_with_scrollbar, 0);

}

// Regression test: the login state was not updated when the settings were applied, so the page still showed that the user was signed in after the session was cleared by applying other API credentials.
TEST_F(SettingsDialogTest, LoginStateIsUpdatedAfterApply) {

  // All pages without saved settings are saved.
  const QStringList groups = Settings().childGroups();
  const QScopeGuard remove_settings = qScopeGuard([&groups]() {
    Settings s;
    const QStringList saved_groups = s.childGroups();
    for (const QString &group : saved_groups) {
      if (!groups.contains(group)) s.remove(group);
    }
  });

  SessionLyricsProvider *provider = new SessionLyricsProvider(&*lyrics_providers_);
  lyrics_providers_->AddProvider(provider);
  QObject::connect(&*dialog_, &SettingsDialog::ReloadSettings, provider, [provider]() { provider->ReloadSettings(); });

  mainwindow_.show();
  dialog_->OpenAtPage(SettingsDialog::Page::Lyrics);
  const LyricsSettingsPage *page = dialog_->findChild<LyricsSettingsPage*>();
  ASSERT_NE(nullptr, page);
  page->findChild<QListWidget*>(u"providers"_s)->setCurrentRow(0);
  const QWidget *signed_in = page->findChild<QWidget*>(u"signed_in"_s);
  ASSERT_NE(nullptr, signed_in);
  ASSERT_FALSE(signed_in->isHidden());

  dialog_->findChild<QDialogButtonBox*>(u"buttonBox"_s)->button(QDialogButtonBox::Apply)->click();
  EXPECT_TRUE(signed_in->isHidden());
  EXPECT_TRUE(page->findChild<QWidget*>(u"button_authenticate"_s)->isVisibleTo(page));

}

}  // namespace
