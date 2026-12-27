# solwindd, Solwind's background service (C++/Qt): the C++ core that takes over from the QML services.
#   cmake -S backend -B backend/build && cmake --build backend/build && ctest --test-dir backend/build
# The daemon tests run on a private D-Bus session of their own (dbus-run-session), never on the user's.
cmake_minimum_required(VERSION 3.21)

# One version for the whole app: the repository's VERSION file
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION" SOLWIND_VERSION)
string(STRIP "${SOLWIND_VERSION}" SOLWIND_VERSION)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION")
# project() takes numbers only; a suffix (0.6.0-rc1) stays in SOLWIND_VERSION
string(REGEX MATCH "^[0-9]+(\\.[0-9]+)*" SOLWIND_VERSION_NUMBER "${SOLWIND_VERSION}")

project(solwindd VERSION ${SOLWIND_VERSION_NUMBER} LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

# Gui only for QColor: the keyboard's colour maths must be the QML app's to the bit (no window, no QGuiApplication)
find_package(Qt6 6.5 REQUIRED COMPONENTS Core DBus Gui Network)
qt_standard_project_setup()
include(GNUInstallDirs)

# The plugin SDK's id: the version plus a hash of the headers a plugin is built against (their classes' layout). A
# plugin carries the id it was built with and solwindd loads only its own: changed headers with the same VERSION (a
# development build) refuse old plugins instead of loading them. Editing a header reconfigures.
set(SOLWIND_SDK_HEADERS src/core/Cmd.h src/core/CommandQueue.h src/core/JsCompat.h src/core/Paths.h src/plugins/FanPlugin.h
    src/plugins/FanService.h src/plugins/KeyboardPlugin.h src/plugins/PluginHost.h src/plugins/SolwindPlugin.h
    src/plugins/Sysfs.h)
set(_sdk_hashes "")
foreach(h IN LISTS SOLWIND_SDK_HEADERS)
    file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/${h}" _h)
    string(APPEND _sdk_hashes "${_h}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${h}")
endforeach()
string(SHA256 _sdk_hash "${_sdk_hashes}")
string(SUBSTRING "${_sdk_hash}" 0 12 _sdk_hash)
set(SOLWIND_SDK_ID "${SOLWIND_VERSION}+${_sdk_hash}")

# The plugin SDK (libsolwind-sdk.so): the plugin interfaces and what plugins share with the core. solwindd and every
# plugin it loads use this one copy (one QMetaObject per interface, one typeinfo, one Cmd); next to solwindd
add_library(solwind_sdk SHARED
    src/core/Cmd.cpp
    src/core/CommandQueue.cpp
    src/core/JsCompat.cpp
    src/core/Paths.cpp
    src/plugins/FanPlugin.h
    src/plugins/FanService.h
    src/plugins/KbdHelpers.cpp
    src/plugins/KeyboardPlugin.h
    src/plugins/PluginHost.h
    src/plugins/SolwindPlugin.h
    src/plugins/Sysfs.cpp
    src/plugins/Sysfs.h
)
set_target_properties(solwind_sdk PROPERTIES OUTPUT_NAME solwind-sdk LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_include_directories(solwind_sdk PUBLIC src)
target_link_libraries(solwind_sdk PUBLIC Qt6::Core Qt6::Gui)
target_compile_definitions(solwind_sdk PUBLIC QT_NO_CAST_FROM_ASCII QT_NO_CAST_TO_ASCII SOLWIND_SDK_ID="${SOLWIND_SDK_ID}"
                                       PRIVATE SOLWIND_SOURCE_APP_DIR="${CMAKE_CURRENT_SOURCE_DIR}/..")
target_compile_options(solwind_sdk PUBLIC -Wall -Wextra)
add_library(Solwind::sdk ALIAS solwind_sdk)
include(cmake/SolwindPlugin.cmake)

# The SDK as a CMake package (find_package(SolwindSdk)), so a plugin's source builds without Solwind's tree:
# <build>/sdk for this build folder (solwind-plugin run from a source checkout), <build>/sdk-install for make install
# (into <prefix>/lib/cmake/SolwindSdk, with the headers in <prefix>/include/solwind)
set(SOLWIND_SDK_PREFIX_NOTE "This build folder's SDK.")
set(SOLWIND_SDK_ROOT "set(_solwind_lib \"${CMAKE_BINARY_DIR}\")\nset(_solwind_include \"${CMAKE_CURRENT_SOURCE_DIR}/src\")")
configure_file(cmake/SolwindSdkConfig.cmake.in "${CMAKE_BINARY_DIR}/sdk/SolwindSdkConfig.cmake" @ONLY)
configure_file(cmake/SolwindPlugin.cmake "${CMAKE_BINARY_DIR}/sdk/SolwindPlugin.cmake" COPYONLY)
set(SOLWIND_SDK_PREFIX_NOTE "Installed: <prefix>/lib/cmake/SolwindSdk; the library in <prefix>/lib/solwind, the headers in <prefix>/include/solwind.")
set(SOLWIND_SDK_ROOT "get_filename_component(_solwind_prefix \"\${CMAKE_CURRENT_LIST_DIR}/../../..\" ABSOLUTE)\nset(_solwind_lib \"\${_solwind_prefix}/lib/solwind\")\nset(_solwind_include \"\${_solwind_prefix}/include/solwind\")")
configure_file(cmake/SolwindSdkConfig.cmake.in "${CMAKE_BINARY_DIR}/sdk-install/SolwindSdkConfig.cmake" @ONLY)
configure_file(cmake/SolwindPlugin.cmake "${CMAKE_BINARY_DIR}/sdk-install/SolwindPlugin.cmake" COPYONLY)
# (the headers make install puts into <prefix>/include/solwind, by their path under src/)
file(WRITE "${CMAKE_BINARY_DIR}/sdk-install/headers.txt" "")
foreach(h IN LISTS SOLWIND_SDK_HEADERS)
    file(APPEND "${CMAKE_BINARY_DIR}/sdk-install/headers.txt" "${h}\n")
endforeach()

# What solwindd's JSON fan plugins and solwind-helper share (Qt Core only): the JSON fan plugin's description and the
# code that writes its driver files. It uses the SDK's sysfs helpers; whoever links it brings them (solwindd: the SDK,
# solwind-helper: its own copy, it loads no SDK)
add_library(solwind_fan STATIC src/fan/FanDriver.cpp src/fan/FanDriver.h src/fan/JsonFanSpec.cpp src/fan/JsonFanSpec.h
    src/fan/JsonRead.h src/fan/PluginFiles.cpp src/fan/PluginFiles.h src/fan/RootFiles.cpp src/fan/RootFiles.h)
target_include_directories(solwind_fan PUBLIC src)
target_link_libraries(solwind_fan PUBLIC Qt6::Core)
target_compile_definitions(solwind_fan PUBLIC QT_NO_CAST_FROM_ASCII QT_NO_CAST_TO_ASCII)
target_compile_options(solwind_fan PUBLIC -Wall -Wextra)

# solwind-helper (docs/HELPER.md): root, the only process that writes fan files. Qt Core and Network (its socket), the
# fan library and its own copy of the sysfs helpers: it loads no SDK and no plugin code.
find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBSYSTEMD REQUIRED IMPORTED_TARGET libsystemd)
# (the server alone: a test can link it next to solwindd's core, which brings the sysfs helpers from the SDK)
add_library(solwind_helper_lib STATIC src/helper/HelperServer.cpp src/helper/HelperServer.h src/helper/AdminTool.cpp
    src/helper/AdminTool.h)
target_include_directories(solwind_helper_lib PUBLIC src)
target_link_libraries(solwind_helper_lib PUBLIC solwind_fan Qt6::Core Qt6::Network PkgConfig::LIBSYSTEMD)
# its own copy of what it shares with solwindd's sources (not the SDK library: it loads nothing of solwindd's)
add_library(solwind_helper_base STATIC src/plugins/Sysfs.cpp src/core/SystemdWatchdog.cpp src/core/UnixSignals.cpp)
target_include_directories(solwind_helper_base PUBLIC src)
target_link_libraries(solwind_helper_base PUBLIC Qt6::Core)
target_compile_definitions(solwind_helper_base PUBLIC QT_NO_CAST_FROM_ASCII QT_NO_CAST_TO_ASCII)
add_executable(solwind-helper src/helper/main.cpp)
target_link_libraries(solwind-helper PRIVATE solwind_helper_lib solwind_helper_base)

# Everything but main(): the tests link the same code the daemon runs
add_library(solwind_core STATIC
    src/core/Alerts.cpp
    src/core/FanController.cpp
    src/core/FanId.cpp
    src/core/FanState.cpp
    src/core/HandBack.cpp
    src/core/HelperClient.cpp
    src/core/WriteBlocked.cpp
    src/core/I18n.cpp
    src/core/JsonFan.cpp
    src/core/JsonKeyboard.cpp
    src/core/JsonPlugin.cpp
    src/core/CoreHost.h
    src/core/KbdIo.cpp
    src/core/KeyboardColors.cpp
    src/core/KeyboardController.cpp
    src/core/KeyboardParse.cpp
    src/core/KeyboardRule.cpp
    src/core/KeyboardScan.cpp
    src/core/KeyboardText.cpp
    src/core/NoFanPlugin.h
    src/core/Notifier.cpp
    src/core/PluginDraft.cpp
    src/core/PluginLoader.cpp
    src/core/SensorReader.cpp
    src/core/Sensors.cpp
    src/core/Settings.cpp
    src/core/SleepWatch.cpp
    src/core/SystemdWatchdog.cpp
    src/core/UnixSignals.cpp
    src/dbus/BusGuard.cpp
    src/dbus/ClientHints.cpp
    src/dbus/DBusUtil.cpp
    src/dbus/DaemonApi.cpp
    src/dbus/FansApi.cpp
    src/dbus/KeyboardApi.cpp
    src/dbus/SensorsApi.cpp
)
# The translations, built in: translations.js -> :/translations.js
qt_add_resources(solwind_core translations PREFIX "/" FILES translations.js)
target_include_directories(solwind_core PUBLIC src)
target_link_libraries(solwind_core PUBLIC solwind_fan solwind_sdk Qt6::Core Qt6::DBus Qt6::Gui Qt6::Network)
target_compile_definitions(solwind_core PUBLIC SOLWIND_VERSION="${SOLWIND_VERSION}"
                                               SOLWIND_SOURCE_APP_DIR="${CMAKE_CURRENT_SOURCE_DIR}/.."
                                               QT_NO_CAST_FROM_ASCII QT_NO_CAST_TO_ASCII)
target_compile_options(solwind_core PUBLIC -Wall -Wextra)

# solwindd's clients of our own (the QML module, solwind watch): its state followed and its methods called over D-Bus,
# with the interface descriptions of docs/dbus built in. Qt Core and D-Bus only.
add_library(solwind_client STATIC src/client/Api.cpp src/client/Api.h src/client/DBusValue.cpp src/client/DBusValue.h
    src/client/SolwindClient.cpp src/client/SolwindClient.h)
set_target_properties(solwind_client PROPERTIES POSITION_INDEPENDENT_CODE ON)
set(SOLWIND_DBUS_XML "${CMAKE_CURRENT_SOURCE_DIR}/../docs/dbus")
qt_add_resources(solwind_client client_api PREFIX "/solwind/api" BASE "${SOLWIND_DBUS_XML}"
    FILES "${SOLWIND_DBUS_XML}/solwind.Daemon.xml" "${SOLWIND_DBUS_XML}/solwind.Fans.xml"
          "${SOLWIND_DBUS_XML}/solwind.Keyboard.xml" "${SOLWIND_DBUS_XML}/solwind.Sensors.xml")
target_include_directories(solwind_client PUBLIC src)
target_link_libraries(solwind_client PUBLIC Qt6::Core Qt6::DBus)
target_compile_definitions(solwind_client PUBLIC QT_NO_CAST_FROM_ASCII QT_NO_CAST_TO_ASCII)
target_compile_options(solwind_client PUBLIC -Wall -Wextra)

add_executable(solwindd src/main.cpp src/cli/CallClient.cpp src/cli/Watch.cpp)
target_link_libraries(solwindd PRIVATE solwind_core solwind_client)
# libsolwind-sdk.so lies next to it (build and install): that folder, and nothing else
set_target_properties(solwindd PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "\$ORIGIN")
install(TARGETS solwindd RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# The plugin tool (solwind plugins / solwind plugin ...): the catalog, downloading and building plugins, as the user.
# A program of its own: solwindd never downloads or builds anything.
set(SOLWIND_PLUGIN_TOOL "${CMAKE_CURRENT_SOURCE_DIR}/src/cli")
set(SOLWIND_PLUGIN_TOOL_SOURCES ${SOLWIND_PLUGIN_TOOL}/PluginTool.cpp ${SOLWIND_PLUGIN_TOOL}/Catalog.cpp
    ${SOLWIND_PLUGIN_TOOL}/CatalogStore.cpp
    ${SOLWIND_PLUGIN_TOOL}/ToolProcess.cpp ${SOLWIND_PLUGIN_TOOL}/Probe.cpp)
add_executable(solwind-plugin src/cli/plugin_main.cpp ${SOLWIND_PLUGIN_TOOL_SOURCES})
target_link_libraries(solwind-plugin PRIVATE solwind_core)
set_target_properties(solwind-plugin PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "\$ORIGIN")

add_subdirectory(qml)

# No plugin is part of Solwind (they are in the Solwind-plugins repository). For development and the tests a checkout
# of it can be built here: -DSOLWIND_PLUGINS_DIR=<checkout> builds every <Brand>/<name> in it into <build>/plugins
# (their CMake files in <build>/plugin-build, so that folder holds only the plugin files)
set(SOLWIND_PLUGINS_DIR "" CACHE PATH "A checkout of Solwind-plugins, built here too (development, tests)")
if(SOLWIND_PLUGINS_DIR)
    file(GLOB _plugin_lists RELATIVE "${SOLWIND_PLUGINS_DIR}" "${SOLWIND_PLUGINS_DIR}/*/*/CMakeLists.txt")
    list(SORT _plugin_lists)
    foreach(f IN LISTS _plugin_lists)
        get_filename_component(d "${f}" DIRECTORY)
        add_subdirectory("${SOLWIND_PLUGINS_DIR}/${d}" "plugin-build/${d}")
    endforeach()
    if(NOT _plugin_lists)
        message(FATAL_ERROR "SOLWIND_PLUGINS_DIR: no <Brand>/<name>/CMakeLists.txt in ${SOLWIND_PLUGINS_DIR}")
    endif()
endif()

option(SOLWIND_BUILD_TESTS "Build the tests" ON)
if(SOLWIND_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
