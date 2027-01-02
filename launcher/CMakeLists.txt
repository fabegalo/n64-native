# n64-native desktop launcher: Qt 6 Quick (LGPL-3.0 modules, linked dynamically).
# A management front end over scripts/client.py and the n64-native CLI. It links no
# hardware, content or AOT code. Built from the project root (N64_LAUNCHER=AUTO|ON|OFF).
# Qt modules: Core, Network, Gui, Qml, Quick, QuickControls2 (Basic style), Svg; the WebP
# image-format plugin, when present, decodes the project banner.
set(qt_lock "${PROJECT_SOURCE_DIR}/deps.lock.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${qt_lock}")
file(READ "${qt_lock}" dependencies)
string(JSON LAUNCHER_QT_VERSION GET "${dependencies}" launcher_qt version)
set(LAUNCHER_QT_COMPONENTS Core Network Gui Qml Quick QuickControls2 Svg)
if(N64_LAUNCHER STREQUAL "ON")
  find_package(Qt6 ${LAUNCHER_QT_VERSION} EXACT REQUIRED COMPONENTS ${LAUNCHER_QT_COMPONENTS})
else()
  find_package(Qt6 ${LAUNCHER_QT_VERSION} EXACT QUIET COMPONENTS ${LAUNCHER_QT_COMPONENTS})
  if(NOT Qt6_FOUND)
    message(STATUS "n64-native launcher: Qt ${LAUNCHER_QT_VERSION} not found, skipped. Set CMAKE_PREFIX_PATH to a Qt 6 "
                   "installation (scripts/bootstrap_qt.py), or -DN64_LAUNCHER=ON to require it.")
    return()
  endif()
endif()
message(STATUS "n64-native launcher: Qt ${Qt6_VERSION}")
get_filename_component(LAUNCHER_PROJECT_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)

qt_add_executable(n64-launcher WIN32 MACOSX_BUNDLE
  src/main.cpp
  src/launcher.cpp src/launcher.hpp
  src/cover_cache.cpp src/cover_cache.hpp src/cover_index.cpp src/cover_index.hpp
  src/console.cpp src/console.hpp
  src/entry.cpp src/entry.hpp
  src/entry_model.cpp src/entry_model.hpp
  src/log_model.hpp
  src/toolchain.cpp src/toolchain.hpp
  src/icon_provider.cpp src/icon_provider.hpp
  src/automation.cpp src/automation.hpp
  src/translation.hpp)
# Next to n64-native in the build tree, as in a package. Qt's DLLs require the DLL C runtime.
set_target_properties(n64-launcher PROPERTIES
  AUTOMOC ON
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
  MSVC_RUNTIME_LIBRARY "MultiThreadedDLL"
  MACOSX_BUNDLE_GUI_IDENTIFIER org.n64native.launcher
  MACOSX_BUNDLE_BUNDLE_NAME n64-native)
target_compile_definitions(n64-launcher PRIVATE
  COVER_REPO="Nintendo_-_Nintendo_64"
  LAUNCHER_VERSION="${N64_VERSION}"
  LAUNCHER_PROJECT_ROOT="${LAUNCHER_PROJECT_ROOT}")
target_include_directories(n64-launcher PRIVATE src)
if(NativeAchievements_DIR)
  # The launcher uses Qt's DLL CRT. Keep its imported target local to this
  # directory so the CLI and generated sessions keep their static CRT.
  if(WIN32)
    set(NativeAchievements_DIR "${NativeAchievements_DIR}/qt")
  endif()
  find_package(NativeAchievements CONFIG REQUIRED NO_DEFAULT_PATH)
  native_achievements_attach(n64-launcher src/main.cpp)
  target_compile_definitions(n64-launcher PRIVATE N64_ACHIEVEMENTS)
endif()
target_link_libraries(n64-launcher PRIVATE Qt6::Core Qt6::Network Qt6::Gui Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::Svg)
if(MSVC)
  # Qt checks __cplusplus. Its imported headers are system headers, outside the project's /W4 policy.
  target_compile_options(n64-launcher PRIVATE /Zc:__cplusplus)
endif()

qt_add_resources(n64-launcher coverdata PREFIX "/" FILES covers.tsv)
set_source_files_properties(qml/Theme.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
if(COMMAND qt_policy)
  qt_policy(SET QTP0004 NEW) # a qmldir for the qml/ directory of the module
endif()
qt_add_qml_module(n64-launcher
  URI NativeLauncher
  VERSION 1.0
  RESOURCE_PREFIX /qt/qml
  QML_FILES
    qml/Main.qml qml/Theme.qml qml/Icon.qml qml/HintToolTip.qml qml/AppButton.qml
    qml/IconButton.qml qml/Card.qml qml/Badge.qml qml/StatusBadge.qml qml/NavItem.qml
    qml/Sidebar.qml qml/PageHeader.qml qml/SectionTitle.qml qml/EmptyState.qml
    qml/SearchField.qml qml/ChipGroup.qml qml/InfoRow.qml qml/SettingRow.qml
    qml/AppSwitch.qml qml/AppComboBox.qml qml/AppScrollBar.qml qml/Spinner.qml
    qml/ProgressLine.qml qml/BrandMark.qml qml/CoverArt.qml qml/GameCard.qml
    qml/GameRow.qml qml/Toasts.qml qml/DropOverlay.qml qml/StatTile.qml
    qml/ConfirmDialog.qml qml/JobDock.qml qml/HomePage.qml qml/LibraryPage.qml
    qml/GameDetails.qml qml/FirmwarePage.qml qml/SettingsPage.qml qml/AboutPage.qml)

set_source_files_properties("${LAUNCHER_PROJECT_ROOT}/docs/assets/n64-native-banner.webp"
  PROPERTIES QT_RESOURCE_ALIAS banner.webp)
set_source_files_properties(assets/app-icon.svg PROPERTIES QT_RESOURCE_ALIAS app-icon.svg)
qt_add_resources(n64-launcher launcher_assets PREFIX /assets
  FILES "${LAUNCHER_PROJECT_ROOT}/docs/assets/n64-native-banner.webp" assets/app-icon.svg)
qt_add_resources(n64-launcher launcher_i18n PREFIX /i18n BASE i18n FILES i18n/pt_BR.json)

# Windows: embed the executable icon. A development build also copies the Qt runtime next
# to the executable so it starts from Explorer; packages deploy it in scripts/package.py.
if(WIN32)
  target_sources(n64-launcher PRIVATE assets/app-icon.rc)
  option(N64_LAUNCHER_DEPLOY "Copy the Qt runtime next to n64-launcher.exe in the build tree" ON)
  # Not cached: it must follow the Qt kit when Qt6_DIR changes.
  find_program(LAUNCHER_WINDEPLOYQT windeployqt NO_CACHE NO_DEFAULT_PATH HINTS "${Qt6_DIR}/../../../bin")
  if(N64_LAUNCHER_DEPLOY AND LAUNCHER_WINDEPLOYQT)
    add_custom_command(TARGET n64-launcher POST_BUILD
      COMMAND "${CMAKE_COMMAND}" -DWINDEPLOYQT=${LAUNCHER_WINDEPLOYQT} -DQML_DIR=${CMAKE_CURRENT_SOURCE_DIR}/qml
              -DTARGET=$<TARGET_FILE:n64-launcher> -P "${CMAKE_CURRENT_SOURCE_DIR}/deploy.cmake"
      VERBATIM)
  endif()
  install(TARGETS n64-launcher RUNTIME DESTINATION .)
  install(FILES probe.py DESTINATION launcher)
endif()

# Scripted runs of the real window on the offscreen platform, against synthetic
# content generated at test time (no ROM or firmware is used or shipped).
set(LAUNCHER_TEST_DIR "${CMAKE_CURRENT_BINARY_DIR}/launcher-test")
add_test(NAME launcher.fixtures COMMAND "${Python3_EXECUTABLE}"
  "${CMAKE_CURRENT_SOURCE_DIR}/tests/make_fixtures.py" "${LAUNCHER_TEST_DIR}")
add_test(NAME launcher.probe COMMAND "${Python3_EXECUTABLE}"
  "${CMAKE_CURRENT_SOURCE_DIR}/tests/probe_test.py" "${LAUNCHER_TEST_DIR}/content")
add_test(NAME launcher.ui-import COMMAND n64-launcher --automate --data-dir "${LAUNCHER_TEST_DIR}/data"
  --python "${Python3_EXECUTABLE}" --import "${LAUNCHER_TEST_DIR}/content" --expect-entries 6 --expect-ready 4)
add_test(NAME launcher.ui-restore COMMAND n64-launcher --automate --data-dir "${LAUNCHER_TEST_DIR}/data"
  --python "${Python3_EXECUTABLE}" --expect-entries 6 --expect-ready 4)
add_test(NAME launcher.self-test COMMAND n64-launcher --self-test)
set_tests_properties(launcher.fixtures PROPERTIES FIXTURES_SETUP launcher_content)
set_tests_properties(launcher.probe PROPERTIES FIXTURES_REQUIRED launcher_content
  ENVIRONMENT "N64_NATIVE_CLI=$<TARGET_FILE:n64-native>")
set_tests_properties(launcher.ui-import PROPERTIES FIXTURES_REQUIRED launcher_content FIXTURES_SETUP launcher_library
  PASS_REGULAR_EXPRESSION "automation: passed" FAIL_REGULAR_EXPRESSION "automation: FAIL")
set_tests_properties(launcher.ui-restore PROPERTIES FIXTURES_REQUIRED "launcher_content;launcher_library"
  PASS_REGULAR_EXPRESSION "automation: loaded 6 entries.*automation: passed" FAIL_REGULAR_EXPRESSION "automation: FAIL")
# The save checks of the UI tests stay inside the test directory.
set(LAUNCHER_TEST_ENV "QT_QPA_PLATFORM=offscreen" "QT_QUICK_BACKEND=software" "N64_LAUNCHER_CLI_DATA=${LAUNCHER_TEST_DIR}/cli"
  "N64_NATIVE_CLI=$<TARGET_FILE:n64-native>")
if(WIN32)
  get_target_property(LAUNCHER_QT_CORE Qt6::Core IMPORTED_LOCATION_RELEASE)
  if(NOT LAUNCHER_QT_CORE)
    get_target_property(LAUNCHER_QT_CORE Qt6::Core LOCATION)
  endif()
  get_filename_component(LAUNCHER_QT_BIN "${LAUNCHER_QT_CORE}" DIRECTORY)
  get_filename_component(LAUNCHER_QT_PREFIX "${LAUNCHER_QT_BIN}" DIRECTORY)
  list(APPEND LAUNCHER_TEST_ENV "QT_QPA_PLATFORM_PLUGIN_PATH=${LAUNCHER_QT_PREFIX}/plugins/platforms"
    "QT_QPA_FONTDIR=$ENV{WINDIR}/Fonts")
  set_tests_properties(launcher.ui-import launcher.ui-restore launcher.self-test PROPERTIES
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${LAUNCHER_QT_BIN}")
endif()
set_tests_properties(launcher.ui-import launcher.ui-restore PROPERTIES TIMEOUT 180)
set_tests_properties(launcher.ui-import launcher.ui-restore launcher.self-test PROPERTIES ENVIRONMENT "${LAUNCHER_TEST_ENV}")
set_tests_properties(launcher.self-test PROPERTIES TIMEOUT 30 PASS_REGULAR_EXPRESSION "self-test: ok")

add_executable(launcher-cover-tests tests/cover_cache_test.cpp src/cover_cache.cpp src/cover_cache.hpp)
set_target_properties(launcher-cover-tests PROPERTIES AUTOMOC ON MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
target_include_directories(launcher-cover-tests PRIVATE src)
target_compile_definitions(launcher-cover-tests PRIVATE COVER_REPO="fixture")
target_link_libraries(launcher-cover-tests PRIVATE Qt6::Core Qt6::Network Qt6::Gui)
add_test(NAME launcher.covers COMMAND launcher-cover-tests)
set_tests_properties(launcher.covers PROPERTIES TIMEOUT 15)
if(WIN32)
  set_tests_properties(launcher.covers PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()
