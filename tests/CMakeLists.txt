# SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
#
# SPDX-License-Identifier: CC0-1.0

find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS Widgets DBus Quick Qml Test)

foreach(stage RANGE 1 2)
    add_library(startup-plugin-${stage} MODULE startupplugin.cpp)
    target_include_directories(startup-plugin-${stage} PRIVATE ../interfaces)
    target_compile_definitions(startup-plugin-${stage} PRIVATE TEST_PLUGIN_STAGE=${stage})
    target_link_libraries(startup-plugin-${stage} PRIVATE Qt${QT_VERSION_MAJOR}::Widgets)
endforeach()

add_test(NAME tray-plugin-event-dispatch
    COMMAND trayplugin-loader -platform offscreen -p
        "$<TARGET_FILE:startup-plugin-1>;$<TARGET_FILE:startup-plugin-2>")
# The real loader initializes file logging before loading either test plugin.
# Package builders may have no writable home; keep its cache in this build.
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tray-plugin-event-dispatch-cache")
set_tests_properties(tray-plugin-event-dispatch PROPERTIES
    ENVIRONMENT "USE_DEFAULT_PLATFORMTHEME=1;QT_LOGGING_RULES=*.debug=false;DSG_DCONFIG_BACKEND_TYPE=FileBackend;WAYLAND_DISPLAY=tray-test-outer;QT_WAYLAND_SHELL_INTEGRATION=tray-test-shell;DSG_APP_ID=tray-test-app;QT_IM_MODULE=tray-test-im;QT_SCALE_FACTOR=2"
    TIMEOUT 15)
# Debian disables build RPATH, and the interface library is not installed when
# dh_auto_test runs. Always test the library from this build, not a system copy.
set_property(TEST tray-plugin-event-dispatch APPEND PROPERTY ENVIRONMENT
    "LD_LIBRARY_PATH=$<TARGET_FILE_DIR:dockpluginmanager-interface>"
    "XDG_CACHE_HOME=${CMAKE_CURRENT_BINARY_DIR}/tray-plugin-event-dispatch-cache")

# Manual integration test: needs an isolated D-Bus session, not a desktop.
# Keep it out of package-build tests, like test_systemd_lifecycle.py.
find_package(Dtk${DTK_VERSION_MAJOR} REQUIRED COMPONENTS Core)
add_executable(power-dbus-cache-test EXCLUDE_FROM_ALL
    powerdbuscache.cpp
    ../plugins/dde-dock/power/dbus/dbuspower.cpp
    ../plugins/dde-dock/power/dbus/dbuspower.h)
target_include_directories(power-dbus-cache-test PRIVATE ../plugins/dde-dock/power/dbus)
target_link_libraries(power-dbus-cache-test PRIVATE Qt${QT_VERSION_MAJOR}::DBus Dtk${DTK_VERSION_MAJOR}::Core)

# Exercise a real X11 disconnect on a private server without a desktop session.
find_program(XVFB_EXECUTABLE Xvfb)
if(XVFB_EXECUTABLE)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(TRAY_X11_TEST REQUIRED IMPORTED_TARGET
        x11 xcb xcb-image xcb-composite xcb-shape xcb-util xcb-xtest xcb-res xcb-ewmh)
    qt_add_executable(tray-x11-disconnect-test
        x11disconnect.cpp
        ../plugins/application-tray/util.cpp
        ../plugins/application-tray/util.h)
    target_include_directories(tray-x11-disconnect-test PRIVATE ../plugins/application-tray)
    target_link_libraries(tray-x11-disconnect-test PRIVATE
        Qt${QT_VERSION_MAJOR}::Gui
        PkgConfig::TRAY_X11_TEST)
    add_test(NAME tray-x11-disconnect
        COMMAND tray-x11-disconnect-test "${XVFB_EXECUTABLE}")
    add_test(NAME tray-x11-existing-error
        COMMAND tray-x11-disconnect-test "${XVFB_EXECUTABLE}" --error-before-dispatch)
    set_tests_properties(tray-x11-disconnect tray-x11-existing-error PROPERTIES TIMEOUT 15)
endif()

add_executable(timeformat_test
    timeformat_test.cpp
    ../plugins/dde-dock/datetime/timeformat.cpp
)
target_include_directories(timeformat_test PRIVATE ../plugins/dde-dock/datetime)
target_link_libraries(timeformat_test PRIVATE
    Qt${QT_VERSION_MAJOR}::Core
    Qt${QT_VERSION_MAJOR}::Test
)

add_test(NAME timeformat_test COMMAND timeformat_test)

# Mail tray card plugin unit tests (gtest). The suite talks to a private
# session bus with fake org.deepin.mail / ApplicationManager1 services
# (see mail-plugin/dsputils.h); the bootstrap only engages when the filter
# selects the mail suites, so always run it with an explicit filter.
find_package(GTest REQUIRED)
find_package(Dtk${DTK_VERSION_MAJOR} REQUIRED COMPONENTS Core Gui)
add_executable(mail-plugin-test
    mail-plugin/main.cpp
    mail-plugin/dsputils.h
    mail-plugin/ut_mailprober.cpp
    mail-plugin/ut_mailcontroller.cpp
    mail-plugin/ut_mailplugin.cpp
    ../plugins/dde-dock/mail/mailplugin.cpp
    ../plugins/dde-dock/mail/mailcontroller.cpp
    ../plugins/dde-dock/mail/mailprober.cpp
    ../plugins/dde-dock/mail/maillog.cpp
)
target_include_directories(mail-plugin-test PRIVATE
    ../interfaces
    ../plugins/dde-dock/mail
    mail-plugin
)
target_link_libraries(mail-plugin-test PRIVATE
    Qt${QT_VERSION_MAJOR}::Widgets
    Qt${QT_VERSION_MAJOR}::DBus
    Qt${QT_VERSION_MAJOR}::Quick
    Qt${QT_VERSION_MAJOR}::Qml
    Dtk${DTK_VERSION_MAJOR}::Core
    Dtk${DTK_VERSION_MAJOR}::Gui
    GTest::gtest
)
# The suites assert against plugin internals (JSON parsers, scan state),
# matching the upstream deepin-mail test build: -fno-access-control
# allows reaching private members without friend declarations.
target_compile_options(mail-plugin-test PRIVATE -fno-access-control)
add_test(NAME mail-plugin-test
    COMMAND mail-plugin-test
        --gtest_filter=MailProberTest.*:MailControllerTest.*:MailPluginTest.*)

# XEmbed requests without an input origin or surface must fail immediately.
find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS WaylandClient)
if(Qt${QT_VERSION_MAJOR}_VERSION VERSION_GREATER_EQUAL 6.10)
    find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS GuiPrivate WaylandClientPrivate)
endif()
add_executable(tray-xembed-move-test xembedmove.cpp)
target_include_directories(tray-xembed-move-test PRIVATE
    ${CMAKE_BINARY_DIR}/src/tray-wayland-integration)
target_link_libraries(tray-xembed-move-test PRIVATE
    dockpluginmanager
    Qt${QT_VERSION_MAJOR}::GuiPrivate
    Qt${QT_VERSION_MAJOR}::WaylandClientPrivate
    Qt${QT_VERSION_MAJOR}::Test)
add_test(NAME tray-xembed-move COMMAND tray-xembed-move-test -platform offscreen)
set_tests_properties(tray-xembed-move PROPERTIES
    ENVIRONMENT "LD_LIBRARY_PATH=$<TARGET_FILE_DIR:dockpluginmanager>:$<TARGET_FILE_DIR:dockpluginmanager-interface>"
    TIMEOUT 10)
