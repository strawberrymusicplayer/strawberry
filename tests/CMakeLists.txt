add_custom_target(strawberry_tests echo "Running Strawberry tests" WORKING_DIRECTORY ${CURRENT_BINARY_DIR})
add_custom_target(build_tests WORKING_DIRECTORY ${CURRENT_BINARY_DIR})
add_dependencies(strawberry_tests build_tests)

add_definitions(-DGTEST_USE_OWN_TR1_TUPLE=1)

set(TESTUTILS-SOURCES
  src/environmentvariablerestorer.cpp
  src/mock_networkaccessmanager.cpp
  src/mock_playlistitem.cpp
  src/test_utils.cpp
)

set(TESTUTILS-MOC-HEADERS src/mock_networkaccessmanager.h src/test_utils.h)

qt_wrap_cpp(TESTUTILS-SOURCES-MOC ${TESTUTILS-MOC-HEADERS})

add_library(test_utils OBJECT EXCLUDE_FROM_ALL ${TESTUTILS-SOURCES} ${TESTUTILS-SOURCES-MOC})
target_include_directories(test_utils PRIVATE
  ${CMAKE_BINARY_DIR}/src
  ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(test_utils PRIVATE
  GTest::gtest
  GTest::gmock
  Qt${QT_VERSION_MAJOR}::Core
  Qt${QT_VERSION_MAJOR}::Widgets
  Qt${QT_VERSION_MAJOR}::Network
  Qt${QT_VERSION_MAJOR}::Sql
  Qt${QT_VERSION_MAJOR}::Test
)

qt_add_resources(TEST-RESOURCE-SOURCES data/testdata.qrc ${CMAKE_SOURCE_DIR}/data/data.qrc ${CMAKE_SOURCE_DIR}/data/icons.qrc)

add_library(test_main STATIC EXCLUDE_FROM_ALL ${TEST-RESOURCE-SOURCES} src/main.cpp)
target_include_directories(test_main PRIVATE
  ${CMAKE_BINARY_DIR}/src
  ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(test_main PRIVATE
  ${CMAKE_THREAD_LIBS_INIT}
  PkgConfig::GLIB
  PkgConfig::GOBJECT
  PkgConfig::GSTREAMER_BASE
  Qt${QT_VERSION_MAJOR}::Core
  Qt${QT_VERSION_MAJOR}::Widgets
  strawberry_lib
)

add_library(test_gui_main STATIC EXCLUDE_FROM_ALL ${TEST-RESOURCE-SOURCES} src/main.cpp)
target_include_directories(test_gui_main PRIVATE
  ${CMAKE_BINARY_DIR}/src
  ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(test_gui_main PRIVATE
  ${CMAKE_THREAD_LIBS_INIT}
  PkgConfig::GLIB
  PkgConfig::GOBJECT
  PkgConfig::GSTREAMER_BASE
  Qt${QT_VERSION_MAJOR}::Core
  Qt${QT_VERSION_MAJOR}::Widgets
  strawberry_lib
)
set_target_properties(test_gui_main PROPERTIES COMPILE_DEFINITIONS GUI)

# Given a file foo_test.cpp, creates a target foo_test and adds it to the test target.
macro(add_test_file test_source gui_required)
    get_filename_component(TEST_NAME ${test_source} NAME_WE)
    add_executable(${TEST_NAME} EXCLUDE_FROM_ALL ${test_source})
    target_include_directories(${TEST_NAME} PRIVATE
      ${CMAKE_BINARY_DIR}/src
      ${CMAKE_SOURCE_DIR}/src
    )
    target_link_libraries(${TEST_NAME} PRIVATE
      ${CMAKE_THREAD_LIBS_INIT}
      PkgConfig::GLIB
      PkgConfig::GOBJECT
      PkgConfig::GSTREAMER_BASE
      PkgConfig::GSTREAMER_APP
      Qt${QT_VERSION_MAJOR}::Core
      Qt${QT_VERSION_MAJOR}::Concurrent
      Qt${QT_VERSION_MAJOR}::Network
      Qt${QT_VERSION_MAJOR}::Sql
      Qt${QT_VERSION_MAJOR}::Test
      Qt${QT_VERSION_MAJOR}::Widgets
    )
    target_link_libraries(${TEST_NAME} PRIVATE test_utils)
    set(GUI_REQUIRED ${gui_required})
    if(GUI_REQUIRED)
      target_link_libraries(${TEST_NAME} PRIVATE test_gui_main)
    else()
      target_link_libraries(${TEST_NAME} PRIVATE test_main)
    endif()

    add_test(NAME ${TEST_NAME} COMMAND ${CMAKE_CURRENT_BINARY_DIR}/${TEST_NAME}${CMAKE_EXECUTABLE_SUFFIX})
    set_tests_properties(${TEST_NAME} PROPERTIES TIMEOUT 600)
    add_custom_command(TARGET strawberry_tests POST_BUILD COMMAND ${CMAKE_CTEST_COMMAND} --test-dir ${CMAKE_CURRENT_BINARY_DIR} --tests-regex "^${TEST_NAME}$" --verbose --no-tests=error VERBATIM)
    add_dependencies(build_tests ${TEST_NAME})
endmacro(add_test_file)

add_test_file(src/utilities_test.cpp false)
add_test_file(src/screenutils_test.cpp true)
add_test_file(src/filemanagerutils_test.cpp true)
add_test_file(src/commandlineoptions_test.cpp false)
add_test_file(src/translations_test.cpp false)
add_test_file(src/song_test.cpp false)
add_test_file(src/diskutils_test.cpp false)
add_test_file(src/database_test.cpp false)
add_test_file(src/devicedatabasebackend_test.cpp false)
add_test_file(src/scopedsqltransaction_test.cpp false)
add_test_file(src/sqlquery_test.cpp false)
add_test_file(src/stylesheetloader_test.cpp true)
add_test_file(src/taskmanager_test.cpp false)
add_test_file(src/networkproxyfactory_test.cpp false)
add_test_file(src/threadsafenetworkdiskcache_test.cpp false)
add_test_file(src/networkaccessmanager_test.cpp false)
add_test_file(src/httpbaserequest_test.cpp false)
add_test_file(src/oauthenticator_test.cpp true)
add_test_file(src/temporaryfile_test.cpp false)
add_test_file(src/transcoder_test.cpp false)
add_test_file(src/transcoderoptions_test.cpp true)
add_test_file(src/transcoderoptionsopus_test.cpp true)
add_test_file(src/filesystemmusicstorage_test.cpp false)
if(UNIX)
  add_test_file(src/filewriteguard_test.cpp false)
endif()
add_test_file(src/player_test.cpp true)
add_test_file(src/deletefiles_test.cpp false)
add_test_file(src/deviceview_test.cpp true)
add_test_file(src/deviceproperties_test.cpp true)
add_test_file(src/devicemanager_test.cpp true)
add_test_file(src/concurrentrun_test.cpp false)
add_test_file(src/mergedproxymodel_test.cpp false)
add_test_file(src/simpletreemodel_test.cpp false)
add_test_file(src/settingsmigration_test.cpp false)
add_test_file(src/imageutils_test.cpp false)
add_test_file(src/sqlite_test.cpp false)
add_test_file(src/gststartup_test.cpp false)
add_test_file(src/gstthreadtaskpool_test.cpp false)
add_test_file(src/gstengine_test.cpp false)
add_test_file(src/gstenginepipeline_test.cpp false)
add_test_file(src/gstpadutils_test.cpp false)
if(HAVE_GSTFASTSPECTRUM)
  add_test_file(src/gstfastspectrum_test.cpp false)
endif()
if(HAVE_CHROMAPRINT)
  add_test_file(src/chromaprinter_test.cpp false)
endif()
if(HAVE_EBUR128)
  add_test_file(src/ebur128analysis_test.cpp false)
endif()
add_test_file(src/streammetadataparser_test.cpp false)
add_test_file(src/tagger_test.cpp false)
add_test_file(src/taggerfilelocks_test.cpp false)
if(HAVE_STREAMTAGREADER)
  add_test_file(src/streamtagreader_test.cpp false)
endif()
add_test_file(src/collectionbackend_test.cpp false)
add_test_file(src/collectionwatcher_test.cpp false)
add_test_file(src/collectionmodel_test.cpp true)
add_test_file(src/collectionview_test.cpp true)
# The album cover thumbnails depend on the device pixel ratio, so they are also tested with a scaled display.
add_test(NAME collectionmodel_test_scale_factor_2 COMMAND ${CMAKE_CURRENT_BINARY_DIR}/collectionmodel_test${CMAKE_EXECUTABLE_SUFFIX} --gtest_filter=*Thumbnail*)
set_tests_properties(collectionmodel_test_scale_factor_2 PROPERTIES ENVIRONMENT QT_SCALE_FACTOR=2)
add_test_file(src/collectionmanager_test.cpp true)
add_test_file(src/savedgroupingmanager_test.cpp false)
add_test_file(src/collectionfilterwidget_test.cpp true)
add_test_file(src/streamingfavoritesview_test.cpp true)
# The header of the view includes the generated headers of its forms.
target_include_directories(streamingfavoritesview_test PRIVATE ${CMAKE_BINARY_DIR})
add_test_file(src/streamingsearchview_test.cpp true)
add_test_file(src/equalizer_test.cpp true)
add_test_file(src/playlist_test.cpp true)
add_test_file(src/playlistview_test.cpp true)
add_test_file(src/queueview_test.cpp true)
add_test_file(src/playlistmanager_test.cpp true)
add_test_file(src/playlistbackend_test.cpp false)
add_test_file(src/playlistlistmodel_test.cpp false)
add_test_file(src/playlistlistview_test.cpp true)
add_test_file(src/playlisttabbar_test.cpp true)
add_test_file(src/songplaylistitem_test.cpp false)
add_test_file(src/songloader_test.cpp false)
add_test_file(src/smartplaylistsearch_test.cpp false)
add_test_file(src/smartplaylistsmodel_test.cpp true)
add_test_file(src/smartplaylistsearchpreview_test.cpp true)
add_test_file(src/smartplaylistsearchtermwidget_test.cpp true)
add_test_file(src/playlistquerygenerator_test.cpp false)
add_test_file(src/filterparser_test.cpp false)
add_test_file(src/parserbase_test.cpp false)
add_test_file(src/xspfparser_test.cpp false)
add_test_file(src/m3uparser_test.cpp false)
add_test_file(src/plsparser_test.cpp false)
add_test_file(src/asxparser_test.cpp false)
add_test_file(src/cueparser_test.cpp false)
add_test_file(src/playlistparsercue_test.cpp true)
add_test_file(src/organizeformat_test.cpp false)
add_test_file(src/organize_test.cpp false)
add_test_file(src/organizedialog_test.cpp true)
add_test_file(src/htmllyricsprovider_test.cpp false)
add_test_file(src/geniuslyricsprovider_test.cpp false)
add_test_file(src/letraslyricsprovider_test.cpp false)
add_test_file(src/lrcliblyricsprovider_test.cpp false)
add_test_file(src/lyricsfetcher_test.cpp false)
add_test_file(src/lyricsprovidercancel_test.cpp false)
add_test_file(src/lyricssearchdialog_test.cpp true)
add_test_file(src/songeditor_test.cpp true)
add_test_file(src/resizabletextedit_test.cpp true)
add_test_file(src/fancytabwidget_test.cpp true)
# The background of the sidebar is drawn on a pixmap with device pixels, so it's also tested with a scaled display.
add_test(NAME fancytabwidget_test_scale_factor_2 COMMAND ${CMAKE_CURRENT_BINARY_DIR}/fancytabwidget_test${CMAKE_EXECUTABLE_SUFFIX} --gtest_filter=*DevicePixels*)
set_tests_properties(fancytabwidget_test_scale_factor_2 PROPERTIES ENVIRONMENT QT_SCALE_FACTOR=2)
add_test_file(src/streamingservices_test.cpp false)
add_test_file(src/analyzerbase_test.cpp true)
# The analyzers draw on pixmaps with device pixels, so they are also tested with a scaled display.
add_test(NAME analyzerbase_test_scale_factor_2 COMMAND ${CMAKE_CURRENT_BINARY_DIR}/analyzerbase_test${CMAKE_EXECUTABLE_SUFFIX} --gtest_filter=*DevicePixels*)
set_tests_properties(analyzerbase_test_scale_factor_2 PROPERTIES ENVIRONMENT QT_SCALE_FACTOR=2)
add_test_file(src/boomanalyzer_test.cpp true)
# The width of the bars is rounded to device pixels, so they are also tested with fractional scaling.
add_test(NAME boomanalyzer_test_scale_factor_1_25 COMMAND ${CMAKE_CURRENT_BINARY_DIR}/boomanalyzer_test${CMAKE_EXECUTABLE_SUFFIX} --gtest_filter=*DevicePixels*)
set_tests_properties(boomanalyzer_test_scale_factor_1_25 PROPERTIES ENVIRONMENT QT_SCALE_FACTOR=1.25)
add_test_file(src/rainbowanalyzer_test.cpp true)
add_test_file(src/blockanalyzer_test.cpp true)
# The width of the columns is rounded to device pixels, so they are also tested with fractional scaling.
add_test(NAME blockanalyzer_test_scale_factor_1_25 COMMAND ${CMAKE_CURRENT_BINARY_DIR}/blockanalyzer_test${CMAKE_EXECUTABLE_SUFFIX} --gtest_filter=*DevicePixels*)
set_tests_properties(blockanalyzer_test_scale_factor_1_25 PROPERTIES ENVIRONMENT QT_SCALE_FACTOR=1.25)
add_test_file(src/analyzercontainer_test.cpp true)
add_test_file(src/transcodedialog_test.cpp true)
add_test_file(src/trackslider_test.cpp true)
add_test_file(src/ratingpainter_test.cpp false)
add_test_file(src/settingspage_test.cpp true)
add_test_file(src/settingsdialog_test.cpp true)
add_test_file(src/appearancesettingspage_test.cpp true)
add_test_file(src/collectionsettingspage_test.cpp true)
add_test_file(src/backendsettingspage_test.cpp true)
add_test_file(src/playlistsettingspage_test.cpp true)
add_test_file(src/transcodersettingspage_test.cpp true)
add_test_file(src/contextsettingspage_test.cpp true)
add_test_file(src/coverssettingspage_test.cpp true)
add_test_file(src/lyricssettingspage_test.cpp true)
add_test_file(src/networkproxysettingspage_test.cpp true)
add_test_file(src/scrobblersettingspage_test.cpp true)
add_test_file(src/contextview_test.cpp true)
if(HAVE_QPA_QPLATFORMNATIVEINTERFACE)
  # The screens of the offscreen platform are changed with the platform native interface.
  target_link_libraries(contextview_test PRIVATE Qt${QT_VERSION_MAJOR}::GuiPrivate)
endif()
add_test_file(src/playingwidget_test.cpp true)
add_test_file(src/fileview_test.cpp true)
add_test_file(src/trackselectiondialog_test.cpp true)
add_test_file(src/albumcoverexporter_test.cpp false)
add_test_file(src/albumcoverchoicecontroller_test.cpp true)
# The cover is shown in device pixels, so it's also tested with a scaled display.
add_test(NAME albumcoverchoicecontroller_test_scale_factor_2 COMMAND ${CMAKE_CURRENT_BINARY_DIR}/albumcoverchoicecontroller_test${CMAKE_EXECUTABLE_SUFFIX} --gtest_filter=*DevicePixels*)
set_tests_properties(albumcoverchoicecontroller_test_scale_factor_2 PROPERTIES ENVIRONMENT QT_SCALE_FACTOR=2)
add_test_file(src/albumcoverloader_test.cpp true)
add_test_file(src/albumcoversearcher_test.cpp true)
add_test_file(src/groupediconview_test.cpp true)
add_test_file(src/albumcovermanager_test.cpp true)
add_test_file(src/coverfromurldialog_test.cpp true)
add_test_file(src/albumcoverfetcher_test.cpp false)
add_test_file(src/coverprovidercancel_test.cpp false)
add_test_file(src/scrobblercache_test.cpp false)
add_test_file(src/audioscrobbler_test.cpp false)
add_test_file(src/listenbrainzscrobbler_test.cpp false)
add_test_file(src/lastfmscrobbler_test.cpp false)
add_test_file(src/radioservices_test.cpp true)
add_test_file(src/radioview_test.cpp true)
add_test_file(src/radiobrowsersearchview_test.cpp true)
target_include_directories(radiobrowsersearchview_test PRIVATE ${CMAKE_BINARY_DIR})
add_test_file(src/errordialog_test.cpp true)
add_test_file(src/aboutdialog_test.cpp true)
target_include_directories(aboutdialog_test PRIVATE ${CMAKE_BINARY_DIR})
add_test_file(src/sqlconsoledialog_test.cpp true)
add_test_file(src/saveplaylistsdialog_test.cpp true)
add_test_file(src/addstreamdialog_test.cpp true)
add_test_file(src/deleteconfirmationdialog_test.cpp true)
add_test_file(src/autoexpandingtreeview_test.cpp true)
add_test_file(src/extendededitor_test.cpp true)
add_test_file(src/loginstatewidget_test.cpp true)
add_test_file(src/multiloadingindicator_test.cpp true)
add_test_file(src/stretchheaderview_test.cpp true)
# The macOS search field is native, so the test is only for the Qt implementation.
if(NOT APPLE)
  add_test_file(src/searchfield_test.cpp true)
endif()
add_test_file(src/tracksliderpopup_test.cpp true)
# The popup is drawn on a pixmap with device pixels, so it's also tested with a scaled display.
add_test(NAME tracksliderpopup_test_scale_factor_2 COMMAND ${CMAKE_CURRENT_BINARY_DIR}/tracksliderpopup_test${CMAKE_EXECUTABLE_SUFFIX} --gtest_filter=*DevicePixels*)
set_tests_properties(tracksliderpopup_test_scale_factor_2 PROPERTIES ENVIRONMENT QT_SCALE_FACTOR=2)
add_test_file(src/freespacebar_test.cpp true)
# The reflection is drawn on an image with device pixels, so it's also tested with a scaled display.
add_test(NAME freespacebar_test_scale_factor_2 COMMAND ${CMAKE_CURRENT_BINARY_DIR}/freespacebar_test${CMAKE_EXECUTABLE_SUFFIX} --gtest_filter=*DevicePixels*)
set_tests_properties(freespacebar_test_scale_factor_2 PROPERTIES ENVIRONMENT QT_SCALE_FACTOR=2)
add_test_file(src/volumeslider_test.cpp true)
# The track is drawn on pixmaps with device pixels, so it's also tested with a scaled display.
add_test(NAME volumeslider_test_scale_factor_2 COMMAND ${CMAKE_CURRENT_BINARY_DIR}/volumeslider_test${CMAKE_EXECUTABLE_SUFFIX} --gtest_filter=*DevicePixels*)
set_tests_properties(volumeslider_test_scale_factor_2 PROPERTIES ENVIRONMENT QT_SCALE_FACTOR=2)
add_test_file(src/osdpretty_test.cpp true)
add_test(NAME osdpretty_test_scale_factor_2 COMMAND ${CMAKE_CURRENT_BINARY_DIR}/osdpretty_test${CMAKE_EXECUTABLE_SUFFIX} --gtest_filter=*DevicePixels*)
set_tests_properties(osdpretty_test_scale_factor_2 PROPERTIES ENVIRONMENT QT_SCALE_FACTOR=2)
if(HAVE_QPA_QPLATFORMNATIVEINTERFACE)
  # The screens of the offscreen platform are changed with the platform native interface.
  target_link_libraries(osdpretty_test PRIVATE Qt${QT_VERSION_MAJOR}::GuiPrivate)
endif()
add_test_file(src/notificationssettingspage_test.cpp true)
if(LINUX)
  add_test_file(src/filesystemwatcherinotify_test.cpp false)
endif()
if(HAVE_ALSA)
  add_test_file(src/alsaaudiodevicelister_test.cpp false)
  add_test_file(src/alsapcmaudiodevicelister_test.cpp false)
endif()

if(HAVE_GIO)
  add_test_file(src/giolister_test.cpp false)
endif()

if(HAVE_MPRIS2)
  add_test_file(src/mpris2_test.cpp true)
  set_target_properties(mpris2_test PROPERTIES AUTOMOC ON)
  target_link_libraries(mpris2_test PRIVATE Qt${QT_VERSION_MAJOR}::DBus)
endif()

add_test_file(src/credentialsmanager_test.cpp false)
add_test_file(src/credentialsblockingbackend_test.cpp false)
if(HAVE_SUBSONIC OR HAVE_JELLYFIN)
  add_test_file(src/passwordsettingspage_test.cpp true)
endif()

if(HAVE_MOODBAR)
  add_test_file(src/moodbarsettingspage_test.cpp true)
  add_test_file(src/moodbarbuilder_test.cpp false)
  add_test_file(src/moodbarloader_test.cpp false)
  add_test_file(src/moodbarpipeline_test.cpp false)
  add_test_file(src/moodbarproxystyle_test.cpp true)
  add_test_file(src/moodbarrenderer_test.cpp true)
endif()
if(HAVE_WAVEFORM)
  add_test_file(src/waveformbuilder_test.cpp false)
  add_test_file(src/waveformpipeline_test.cpp false)
  add_test_file(src/waveformloader_test.cpp false)
  add_test_file(src/waveformcontroller_test.cpp false)
  add_test_file(src/waveformrenderer_test.cpp true)
  add_test_file(src/waveformproxystyle_test.cpp true)
endif()
if(HAVE_TAGFETCHER)
  add_test_file(src/acoustidclient_test.cpp false)
  add_test_file(src/acoustidsettingspage_test.cpp true)
endif()
if(HAVE_AUDIOCD)
  add_test_file(src/cddadevice_test.cpp true)
  target_link_libraries(cddadevice_test PRIVATE PkgConfig::LIBCDIO)
  # The test replaces functions of libcdio.
  if(LINUX)
    add_test_file(src/cddadrive_test.cpp true)
    target_link_libraries(cddadrive_test PRIVATE PkgConfig::LIBCDIO)
  endif()
endif()
if(HAVE_AUDIOCD AND HAVE_TAGFETCHER)
  add_test_file(src/cddasongloader_test.cpp false)
endif()

if(HAVE_MTP)
  add_test_file(src/songmtp_test.cpp false)
  target_link_libraries(songmtp_test PRIVATE PkgConfig::LIBMTP)
  # The test replaces functions of libmtp.
  if(LINUX)
    add_test_file(src/mtpdevice_test.cpp true)
    target_link_libraries(mtpdevice_test PRIVATE PkgConfig::LIBMTP)
  endif()
endif()

if(HAVE_GPOD)
  add_test_file(src/devicelister_test.cpp true)
  add_test_file(src/gpoddevice_test.cpp true)
  target_link_libraries(gpoddevice_test PRIVATE PkgConfig::LIBGPOD PkgConfig::GDK_PIXBUF)
endif()
if(HAVE_PLEX)
  add_test_file(src/plexrequest_test.cpp false)
  add_test_file(src/plexservice_test.cpp true)
  add_test_file(src/plexsettingspage_test.cpp true)
endif()
if(HAVE_JELLYFIN)
  add_test_file(src/jellyfinservice_test.cpp true)
  add_test_file(src/jellyfinsettingspage_test.cpp true)
endif()
if(HAVE_SUBSONIC)
  add_test_file(src/subsonicscrobbler_test.cpp false)
  add_test_file(src/subsonicbaserequest_test.cpp false)
  add_test_file(src/subsonicservice_test.cpp true)
  add_test_file(src/subsonicsettingspage_test.cpp true)
endif()
if(HAVE_TIDAL)
  add_test_file(src/tidalsettingspage_test.cpp true)
endif()
if(HAVE_QOBUZ)
  add_test_file(src/qobuzbaserequest_test.cpp true)
  add_test_file(src/qobuzsettingspage_test.cpp true)
endif()
if(HAVE_TIDAL OR HAVE_QOBUZ OR HAVE_SPOTIFY)
  add_test_file(src/streamingrequest_test.cpp true)
endif()
if(HAVE_SPOTIFY)
  add_test_file(src/spotifyfavoriterequest_test.cpp false)
  add_test_file(src/spotifyrequest_test.cpp true)
  add_test_file(src/spotifysettingspage_test.cpp true)
endif()
if(HAVE_DISCORD_RPC)
  add_test_file(src/discordrpc_test.cpp false)
  add_test_file(src/discordrichpresence_test.cpp true)
endif()
if(MSVC)
  add_test_file(src/winsystemmediatransportcontrols_test.cpp false)
endif()
if(NOT APPLE)
  add_test_file(src/systemtrayicon_test.cpp true)
  if(HAVE_DBUS)
    target_link_libraries(systemtrayicon_test PRIVATE Qt${QT_VERSION_MAJOR}::DBus)
  endif()
  if(HAVE_QPA_QPLATFORMNATIVEINTERFACE)
    # The screens of the offscreen platform are changed with the platform native interface.
    target_link_libraries(systemtrayicon_test PRIVATE Qt${QT_VERSION_MAJOR}::GuiPrivate)
  endif()
  add_test_file(src/behavioursettingspage_test.cpp true)
  qt_add_resources(BEHAVIOURSETTINGSPAGE-TEST-RESOURCE-SOURCES data/translations.qrc)
  target_sources(behavioursettingspage_test PRIVATE ${BEHAVIOURSETTINGSPAGE-TEST-RESOURCE-SOURCES})
endif()
if(HAVE_DBUS AND NOT APPLE)
  add_test_file(src/osddbus_test.cpp true)
  target_link_libraries(osddbus_test PRIVATE Qt${QT_VERSION_MAJOR}::DBus)
endif()
if(HAVE_GLOBALSHORTCUTS)
  add_test_file(src/globalshortcutgrabber_test.cpp true)
  add_test_file(src/globalshortcutsmanager_test.cpp true)
  add_test_file(src/globalshortcutssettingspage_test.cpp true)
  if(HAVE_KGLOBALACCEL_GLOBALSHORTCUTS)
    add_test_file(src/globalshortcutsbackendkglobalaccel_test.cpp true)
    target_link_libraries(globalshortcutsbackendkglobalaccel_test PRIVATE Qt${QT_VERSION_MAJOR}::DBus)
  endif()
endif()

add_custom_target(run_strawberry_tests COMMAND ${CMAKE_CTEST_COMMAND} -V DEPENDS strawberry_tests)

# Live integration tests against real lyrics provider endpoints.
# NOT part of the default test run -- they hit the network and may fail when a provider's API changes or has an outage.
add_executable(lyrics_live_tests EXCLUDE_FROM_ALL src/lyricsproviders_live_test.cpp)
target_include_directories(lyrics_live_tests PRIVATE
  ${CMAKE_BINARY_DIR}/src
  ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(lyrics_live_tests PRIVATE
  ${CMAKE_THREAD_LIBS_INIT}
  PkgConfig::GLIB
  PkgConfig::GOBJECT
  PkgConfig::GSTREAMER_BASE
  GTest::gtest
  GTest::gmock
  Qt${QT_VERSION_MAJOR}::Core
  Qt${QT_VERSION_MAJOR}::Concurrent
  Qt${QT_VERSION_MAJOR}::Network
  Qt${QT_VERSION_MAJOR}::Sql
  Qt${QT_VERSION_MAJOR}::Test
  Qt${QT_VERSION_MAJOR}::Widgets
  test_utils
  test_main
)
