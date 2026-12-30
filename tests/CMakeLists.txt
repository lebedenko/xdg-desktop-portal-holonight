find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_package(Qt6 6.11 REQUIRED COMPONENTS Test)
find_program(DBUS_RUN_SESSION dbus-run-session REQUIRED)
qt_add_executable(portal-tests test_portal.cpp)
set_target_properties(portal-tests PROPERTIES QT_QML_MODULE_NO_IMPORT_SCAN TRUE)
target_link_libraries(portal-tests PRIVATE portal-presentation Qt6::Test Qt6::QuickControls2)
qt_add_resources(portal-tests chooser PREFIX /qt/qml/HolonightPortal BASE ${PROJECT_SOURCE_DIR}/qml
  FILES ${PROJECT_SOURCE_DIR}/qml/Chooser.qml)
add_test(NAME portal-tests COMMAND ${Python3_EXECUTABLE} "${PROJECT_SOURCE_DIR}/scripts/test-lane.py" --framework qt --inventory "${CMAKE_CURRENT_SOURCE_DIR}/lanes.json" --lane portable -- ${DBUS_RUN_SESSION} --config-file=${CMAKE_CURRENT_SOURCE_DIR}/dbus-session.conf
  -- $<TARGET_FILE:portal-tests>)
string(REPLACE ";" ":" runtime_qml "${QML_IMPORT_PATH}")
set_tests_properties(portal-tests PROPERTIES TIMEOUT 60 ENVIRONMENT
  "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software;QML_IMPORT_PATH=${runtime_qml};QT_SCALE_FACTOR=1")
foreach(scale IN ITEMS 1.25 2)
  add_test(NAME portal-chooser-icons-${scale} COMMAND $<TARGET_FILE:portal-tests> chooserIconArtworkAtDisplayScale)
  set_tests_properties(portal-chooser-icons-${scale} PROPERTIES TIMEOUT 30 ENVIRONMENT
    "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software;QML_IMPORT_PATH=${runtime_qml};QT_SCALE_FACTOR=${scale}")
endforeach()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME portal-staged-activation COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/scripts/check-install.py
  ${PROJECT_BINARY_DIR} $<TARGET_FILE:portal-tests> ${HOLONIGHT_PORTAL_SCREENSHOT} ${HOLONIGHT_PORTAL_ACCESS})
set_tests_properties(portal-staged-activation PROPERTIES TIMEOUT 30 ENVIRONMENT
  "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software;QML_IMPORT_PATH=${runtime_qml};LD_LIBRARY_PATH=$<TARGET_FILE_DIR:HolonightFileBrowser::Quick>")
qt_add_executable(portal-native-probe native_probe.cpp demo_controller.cpp demo_controller.h)
set_target_properties(portal-native-probe PROPERTIES QT_QML_MODULE_NO_IMPORT_SCAN TRUE)
target_include_directories(portal-native-probe PRIVATE ${PROJECT_BINARY_DIR})
target_link_libraries(portal-native-probe PRIVATE portal-presentation Qt6::GuiPrivate Qt6::QuickControls2 PkgConfig::WaylandClient PkgConfig::Gio)
qt_add_resources(portal-native-probe chooser PREFIX /qt/qml/HolonightPortal BASE ${PROJECT_SOURCE_DIR}/qml
  FILES ${PROJECT_SOURCE_DIR}/qml/Chooser.qml ${PROJECT_SOURCE_DIR}/qml/AppChooser.qml ${PROJECT_SOURCE_DIR}/qml/Demo.qml)
target_compile_definitions(portal-native-probe PRIVATE DEMO_IMAGE="${PROJECT_SOURCE_DIR}/docs/mockups/app-chooser.png")
foreach(target portal-tests portal-native-probe)
  target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
endforeach()
file(GENERATE OUTPUT ${PROJECT_BINARY_DIR}/native-check.sh CONTENT
  "#!/usr/bin/env bash\nset -euo pipefail\nexport QML_IMPORT_PATH='${runtime_qml}'\nexec '${Python3_EXECUTABLE}' '${PROJECT_SOURCE_DIR}/scripts/private-bus.py' --config '${CMAKE_CURRENT_SOURCE_DIR}/dbus-session.conf' -- '$<TARGET_FILE:portal-native-probe>' \"$@\"\n")

qt_add_executable(portal-settings-tests test_settings.cpp)
set_target_properties(portal-settings-tests PROPERTIES QT_QML_MODULE_NO_IMPORT_SCAN TRUE)
target_link_libraries(portal-settings-tests PRIVATE portal-core Qt6::Test)
add_test(NAME portal-settings-tests COMMAND ${DBUS_RUN_SESSION} --config-file=${CMAKE_CURRENT_SOURCE_DIR}/dbus-session.conf
  -- $<TARGET_FILE:portal-settings-tests>)
set_tests_properties(portal-settings-tests PROPERTIES TIMEOUT 30)

qt_add_executable(portal-demo-tests test_demo.cpp demo_controller.cpp demo_controller.h)
target_compile_definitions(portal-demo-tests PRIVATE DEMO_IMAGE="${PROJECT_SOURCE_DIR}/docs/mockups/app-chooser.png")
set_target_properties(portal-demo-tests PROPERTIES QT_QML_MODULE_NO_IMPORT_SCAN TRUE)
target_link_libraries(portal-demo-tests PRIVATE portal-presentation Qt6::Test Qt6::Quick Qt6::QuickControls2 PkgConfig::Gio)
qt_add_resources(portal-demo-tests demo PREFIX /qt/qml/HolonightPortal BASE ${PROJECT_SOURCE_DIR}/qml
  FILES ${PROJECT_SOURCE_DIR}/qml/Demo.qml ${PROJECT_SOURCE_DIR}/qml/AppChooser.qml)
add_test(NAME portal-demo-tests COMMAND ${DBUS_RUN_SESSION} --config-file=${CMAKE_CURRENT_SOURCE_DIR}/dbus-session.conf
  -- $<TARGET_FILE:portal-demo-tests>)
set_tests_properties(portal-demo-tests PROPERTIES TIMEOUT 30 ENVIRONMENT
  "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software;QML_IMPORT_PATH=${runtime_qml}")

add_custom_target(portal-demo-qmllint
  COMMAND Qt6::qmllint ${PROJECT_SOURCE_DIR}/qml/Demo.qml
  VERBATIM)
add_dependencies(all_qmllint portal-demo-qmllint)

add_test(NAME consumer-test-lane COMMAND ${Python3_EXECUTABLE}
  "${PROJECT_SOURCE_DIR}/scripts/check-test-lane.py")

if(HOLONIGHT_PORTAL_SCREENSHOT)
  add_executable(portal-screenshot-tests test_screenshot.cpp)
  target_link_libraries(portal-screenshot-tests PRIVATE portal-core Qt6::Test)
  target_compile_options(portal-screenshot-tests PRIVATE -Wall -Wextra -Wpedantic)
  add_test(NAME portal-screenshot-tests COMMAND ${DBUS_RUN_SESSION}
    --config-file=${CMAKE_CURRENT_SOURCE_DIR}/dbus-session.conf -- $<TARGET_FILE:portal-screenshot-tests>)
  set_tests_properties(portal-screenshot-tests PROPERTIES TIMEOUT 30)
endif()

if(HOLONIGHT_PORTAL_ACCESS)
  add_executable(portal-access-tests test_access.cpp)
  target_link_libraries(portal-access-tests PRIVATE portal-core Qt6::Test Qt6::Quick Qt6::QuickControls2)
  qt_add_resources(portal-access-tests access_card PREFIX /qt/qml/HolonightPortal BASE ${PROJECT_SOURCE_DIR}/qml
    FILES ${PROJECT_SOURCE_DIR}/qml/AccessCard.qml)
  target_compile_options(portal-access-tests PRIVATE -Wall -Wextra -Wpedantic)
  add_test(NAME portal-access-tests COMMAND ${DBUS_RUN_SESSION}
    --config-file=${CMAKE_CURRENT_SOURCE_DIR}/dbus-session.conf -- $<TARGET_FILE:portal-access-tests>)
  set_tests_properties(portal-access-tests PROPERTIES TIMEOUT 30 ENVIRONMENT
    "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software;QML_IMPORT_PATH=${runtime_qml}")
endif()

qt_add_executable(portal-app-chooser-tests test_app_chooser.cpp)
set_target_properties(portal-app-chooser-tests PROPERTIES QT_QML_MODULE_NO_IMPORT_SCAN TRUE)
target_link_libraries(portal-app-chooser-tests PRIVATE portal-presentation Qt6::Test Qt6::QuickControls2)
target_compile_options(portal-app-chooser-tests PRIVATE -Wall -Wextra -Wpedantic)
qt_add_resources(portal-app-chooser-tests app_chooser PREFIX /qt/qml/HolonightPortal BASE ${PROJECT_SOURCE_DIR}/qml
  FILES ${PROJECT_SOURCE_DIR}/qml/AppChooser.qml)
add_test(NAME portal-app-chooser-tests COMMAND ${DBUS_RUN_SESSION} --config-file=${CMAKE_CURRENT_SOURCE_DIR}/dbus-session.conf
  -- $<TARGET_FILE:portal-app-chooser-tests>)
set_tests_properties(portal-app-chooser-tests PROPERTIES TIMEOUT 30 ENVIRONMENT
  "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software;QML_IMPORT_PATH=${runtime_qml}")
