find_package(Qt6 REQUIRED COMPONENTS Test)

# The fan control loop against recorded behaviour (tst_controlgolden runs control_probe on data/control_scenarios.jsonl)
add_executable(control_probe control_probe.cpp)
target_link_libraries(control_probe PRIVATE solwind_core)

# Every test gets the fake programs (tests/fake: nbfc, systemctl, nvidia-smi, lspci) through TestEnv.h, and the
# plugins' code (linked in; solwindd started by a test loads the plugin files of this build: SOLWIND_PLUGIN_PATH).
# The tests of the plugins and of solwindd with them need a checkout of Solwind-plugins: -DSOLWIND_PLUGINS_DIR.
get_property(SOLWIND_PLUGINS GLOBAL PROPERTY SOLWIND_PLUGINS)
list(TRANSFORM SOLWIND_PLUGINS APPEND -code OUTPUT_VARIABLE SOLWIND_PLUGIN_CODE)
function(solwind_test name)
    add_executable(${name} ${name}.cpp TestEnv.h TestHost.h FakePlugin.h)
    target_link_libraries(${name} PRIVATE solwind_core ${SOLWIND_PLUGIN_CODE} Qt6::Test)
    target_compile_definitions(${name} PRIVATE FAKE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fake"
                                               PLUGINS_DIR="${CMAKE_BINARY_DIR}/plugins")
endfunction()

foreach(t jscompat settings cmd reader sensors control fanstate alerts catalog jsonplugin fanid)
    solwind_test(tst_${t})
    add_test(NAME ${t} COMMAND tst_${t})
endforeach()
target_sources(tst_catalog PRIVATE ${SOLWIND_PLUGIN_TOOL_SOURCES})
solwind_test(tst_catalogstore)
target_sources(tst_catalogstore PRIVATE ${SOLWIND_PLUGIN_TOOL_SOURCES})
add_test(NAME catalogstore COMMAND tst_catalogstore)
solwind_test(tst_controlgolden)
target_compile_definitions(tst_controlgolden PRIVATE CONTROL_PROBE="$<TARGET_FILE:control_probe>" DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
add_dependencies(tst_controlgolden control_probe)
add_test(NAME controlgolden COMMAND tst_controlgolden)
# solwind-helper in this process (its own sysfs copy: it doesn't link the core)
add_executable(tst_helper tst_helper.cpp)
target_link_libraries(tst_helper PRIVATE solwind_helper_lib solwind_helper_base Qt6::Test)
add_test(NAME helper COMMAND tst_helper)
target_compile_definitions(tst_helper PRIVATE HELPER_BIN="$<TARGET_FILE:solwind-helper>")
add_dependencies(tst_helper solwind-helper)
# solwind plugin probe / check
solwind_test(tst_probe)
target_sources(tst_probe PRIVATE ../src/cli/Probe.cpp)
add_test(NAME probe COMMAND tst_probe)
# solwindd's JSON fans through the helper, both in this process (the core brings the sysfs helpers)
solwind_test(tst_jsonhelper)
target_link_libraries(tst_jsonhelper PRIVATE solwind_helper_lib)
add_test(NAME jsonhelper COMMAND tst_jsonhelper)
target_compile_definitions(tst_jsonplugin PRIVATE GUIDE="${CMAKE_CURRENT_SOURCE_DIR}/../../docs/PLUGINS.md")

# solwindd's clients (src/client, solwind watch) against a real solwindd with a JSON plugin, on a bus of their own
find_program(DBUS_RUN_SESSION dbus-run-session REQUIRED)
solwind_test(tst_client)
target_link_libraries(tst_client PRIVATE solwind_client)
target_compile_definitions(tst_client PRIVATE SOLWINDD_PATH="$<TARGET_FILE:solwindd>")
add_dependencies(tst_client solwindd)
add_test(NAME client COMMAND ${DBUS_RUN_SESSION} -- env SOLWIND_TEST_PRIVATE_BUS=1 $<TARGET_FILE:tst_client>)
# The QML module the same way
find_package(Qt6 REQUIRED COMPONENTS Qml)
solwind_test(tst_qml)
target_link_libraries(tst_qml PRIVATE solwind_client Qt6::Qml)
target_compile_definitions(tst_qml PRIVATE SOLWINDD_PATH="$<TARGET_FILE:solwindd>" QML_DIR="${CMAKE_BINARY_DIR}/qml")
add_dependencies(tst_qml solwindd solwindqml)
add_test(NAME qml COMMAND ${DBUS_RUN_SESSION} -- env SOLWIND_TEST_PRIVATE_BUS=1 $<TARGET_FILE:tst_qml>)

set(_needed NBFC-nbfc MSI-msi-fan MSI-msi-ec-keyboard OpenRGB-openrgb HP-hp-wmi-keyboard-zones HP-hp-wmi-rgb-zones)
foreach(t IN LISTS _needed)
    if(NOT TARGET ${t})
        message(STATUS "Tests of the plugins and of solwindd with them skipped: no ${t} (-DSOLWIND_PLUGINS_DIR=<a checkout of Solwind-plugins>)")
        return()
    endif()
endforeach()
# (the HP single light's is a JSON file: next to the built ones, where the tests' solwindd looks)
configure_file("${SOLWIND_PLUGINS_DIR}/HP/hp-wmi-keyboard/hp-wmi-keyboard.plugin.json"
               "${CMAKE_BINARY_DIR}/plugins/HP/hp-wmi-keyboard.plugin.json" COPYONLY)
foreach(t parse monitor nbfcplugin msifan openrgb keyboard)
    solwind_test(tst_${t})
    add_test(NAME ${t} COMMAND tst_${t})
endforeach()
target_sources(tst_msifan PRIVATE ${SOLWIND_PLUGIN_TOOL}/Catalog.cpp)
target_compile_definitions(tst_msifan PRIVATE LISTING="${SOLWIND_PLUGINS_DIR}/catalog/MSI/msi-fan.json")

# Daemon tests start solwindd: always on a private session bus of their own (dbus-run-session), never the user's
# Plugin files for tst_daemon's loader checks (testplugins/<name>.so): built for another SDK (oldsdk), no kind in its
# metadata (nokind), a fan plugin file that makes no fan plugin (emptyfan) or throws while making it (throwfan)
foreach(p oldsdk nokind emptyfan throwfan)
    configure_file(testplugins/${p}/plugin.json.in "${CMAKE_CURRENT_BINARY_DIR}/testplugins/${p}/plugin.json" @ONLY)
    add_library(tst_${p} MODULE testplugins/${p}/Plugin.cpp)
    target_include_directories(tst_${p} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/testplugins/${p}")
    target_link_libraries(tst_${p} PRIVATE solwind_sdk)
    set_target_properties(tst_${p} PROPERTIES PREFIX "" OUTPUT_NAME ${p} LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/testplugins"
                          SKIP_BUILD_RPATH ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
endforeach()
solwind_test(tst_daemon)
target_compile_definitions(tst_daemon PRIVATE SOLWINDD_PATH="$<TARGET_FILE:solwindd>" TEST_PLUGINS="${CMAKE_CURRENT_BINARY_DIR}/testplugins"
                           DBUS_XML_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../docs/dbus")
add_dependencies(tst_daemon solwindd tst_oldsdk tst_nokind tst_emptyfan tst_throwfan ${SOLWIND_PLUGINS})
add_test(NAME daemon COMMAND ${DBUS_RUN_SESSION} -- env SOLWIND_TEST_PRIVATE_BUS=1 $<TARGET_FILE:tst_daemon>)
solwind_test(tst_controld)
target_compile_definitions(tst_controld PRIVATE SOLWINDD_PATH="$<TARGET_FILE:solwindd>")
add_dependencies(tst_controld solwindd ${SOLWIND_PLUGINS})
add_test(NAME controld COMMAND ${DBUS_RUN_SESSION} -- env SOLWIND_TEST_PRIVATE_BUS=1 $<TARGET_FILE:tst_controld>)

