cmake_minimum_required(VERSION 3.25)
project(xdg-desktop-portal-holonight VERSION 0.1.0 LANGUAGES C CXX)

# Installed QML providers follow the standard CMake prefix search path.
set(_qml_prefixes ${CMAKE_PREFIX_PATH})
if(DEFINED ENV{CMAKE_PREFIX_PATH})
  string(REPLACE ":" ";" _prefix_environment "$ENV{CMAKE_PREFIX_PATH}")
  list(APPEND _qml_prefixes ${_prefix_environment})
endif()
foreach(_prefix IN LISTS _qml_prefixes)
  if(IS_DIRECTORY "${_prefix}/lib/qt6/qml")
    list(APPEND QML_IMPORT_PATH "${_prefix}/lib/qt6/qml")
  endif()
endforeach()
if(DEFINED ENV{QML_IMPORT_PATH})
  string(REPLACE ":" ";" _qml_environment "$ENV{QML_IMPORT_PATH}")
  list(APPEND QML_IMPORT_PATH ${_qml_environment})
endif()
list(REMOVE_DUPLICATES QML_IMPORT_PATH)
include(GNUInstallDirs)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
find_package(Qt6 6.11 REQUIRED COMPONENTS Core Gui Quick Qml QuickControls2 DBus Concurrent)
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/xdg-desktop-portal-holonight.qt-build"
  CONTENT "${Qt6_VERSION}\n$<TARGET_SONAME_FILE:Qt6::Core>\n")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/xdg-desktop-portal-holonight.qt-build"
  DESTINATION "${CMAKE_INSTALL_DATADIR}/holonight/qt-build")

find_package(Qt6 ${Qt6_VERSION} EXACT REQUIRED COMPONENTS GuiPrivate)
qt_standard_project_setup(REQUIRES 6.11)
option(HOLONIGHT_PORTAL_ACCESS "Enable the Wayland Access backend" OFF)
if(HOLONIGHT_PORTAL_ACCESS)
  find_package(HolonightQt CONFIG REQUIRED COMPONENTS Wayland)
else()
  find_package(HolonightQt CONFIG REQUIRED)
endif()
find_package(HolonightFileBrowser CONFIG REQUIRED COMPONENTS Core Quick Search Preview PreviewQuick)
find_package(HolonightSearch CONFIG REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(Gio REQUIRED IMPORTED_TARGET gio-unix-2.0)
pkg_check_modules(WaylandClient REQUIRED IMPORTED_TARGET wayland-client)
pkg_check_modules(WaylandProtocols REQUIRED wayland-protocols)
# FindPkgConfig's pkg_get_variable splits spaces into a CMake list.
execute_process(COMMAND "${PKG_CONFIG_EXECUTABLE}" --variable=pkgdatadir wayland-protocols
  OUTPUT_VARIABLE protocols_dir OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
execute_process(COMMAND "${WAYLAND_SCANNER}" --version RESULT_VARIABLE scanner_status
  OUTPUT_QUIET ERROR_QUIET)
if(NOT scanner_status STREQUAL "0")
  message(FATAL_ERROR "Invalid wayland-scanner executable: ${WAYLAND_SCANNER}")
endif()
set(protocol_xml "${protocols_dir}/unstable/xdg-foreign/xdg-foreign-unstable-v2.xml")
if(NOT EXISTS "${protocol_xml}")
  message(FATAL_ERROR "Missing xdg-foreign-v2 protocol XML: ${protocol_xml}. Install wayland-protocols.")
endif()
add_custom_command(OUTPUT xdg-foreign-client.h
  COMMAND ${WAYLAND_SCANNER} client-header ${protocol_xml} xdg-foreign-client.h DEPENDS ${protocol_xml} VERBATIM)
add_custom_command(OUTPUT xdg-foreign.c
  COMMAND ${WAYLAND_SCANNER} private-code ${protocol_xml} xdg-foreign.c DEPENDS ${protocol_xml} VERBATIM)
add_library(portal-wayland STATIC src/wayland_parent.cpp src/wayland_parent.h xdg-foreign.c xdg-foreign-client.h)
target_include_directories(portal-wayland PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(portal-wayland PRIVATE Qt6::GuiPrivate PkgConfig::WaylandClient)
qt_add_library(portal-core STATIC)
qt_add_qml_module(portal-core URI HolonightPortal.Private VERSION 1.0 NO_PLUGIN
  DEPENDENCIES QtQml.Models
  OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/qml/HolonightPortal/Private
  SOURCES src/app_chooser.cpp src/app_chooser.h src/wire.cpp src/filesystem.cpp src/controller.cpp src/controller.h src/backend.cpp src/settings.cpp src/settings.h)
target_sources(portal-core PRIVATE src/application_list_model.cpp src/application_list_model.h
  src/search_coordinator.cpp src/search_coordinator.h
  src/choice_model.cpp src/choice_model.h
  src/validation_coordinator.cpp src/validation_coordinator.h)
target_include_directories(portal-core PUBLIC src)
target_link_libraries(portal-core PRIVATE PkgConfig::Gio PUBLIC HolonightQt::Appearance HolonightQt::ThemeCatalog Qt6::DBus Qt6::Concurrent HolonightFileBrowser::Preview HolonightFileBrowser::Search HolonightSearch::Search)
option(HOLONIGHT_PORTAL_SCREENSHOT "Enable the Wayland Screenshot and PickColor backend" OFF)
set(SCREENSHOT_INTERFACE "")
if(HOLONIGHT_PORTAL_SCREENSHOT)
  find_package(HolonightScreenshot CONFIG REQUIRED)
  target_sources(portal-core PRIVATE src/screenshot.cpp src/screenshot.h)
  target_link_libraries(portal-core PRIVATE HolonightScreenshot::Capture)
  target_compile_definitions(portal-core PUBLIC HOLONIGHT_PORTAL_SCREENSHOT)
  set(SCREENSHOT_INTERFACE "org.freedesktop.impl.portal.Screenshot;")
endif()
set(access_qml)
if(HOLONIGHT_PORTAL_ACCESS)
  set(presentation_xml "${protocols_dir}/stable/presentation-time/presentation-time.xml")
  add_custom_command(OUTPUT presentation-time-client.h presentation-time.c
    COMMAND ${WAYLAND_SCANNER} client-header ${presentation_xml} presentation-time-client.h
    COMMAND ${WAYLAND_SCANNER} private-code ${presentation_xml} presentation-time.c
    DEPENDS ${presentation_xml} VERBATIM)
  target_sources(portal-core PRIVATE src/access.h src/access.cpp src/access_layer.cpp
    presentation-time-client.h presentation-time.c)
  qt_wrap_cpp(portal-core src/access_layer.cpp
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/access.h"
      "${CMAKE_CURRENT_BINARY_DIR}/presentation-time-client.h")
  target_include_directories(portal-core PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
  target_link_libraries(portal-core PRIVATE HolonightQt::Wayland Qt6::GuiPrivate PkgConfig::WaylandClient)
  target_compile_definitions(portal-core PUBLIC HOLONIGHT_PORTAL_ACCESS)
  set(access_qml qml/AccessCard.qml)
  set_source_files_properties(${access_qml} PROPERTIES QT_RESOURCE_ALIAS AccessCard.qml)
  install(FILES packaging/holonight-access.portal DESTINATION ${CMAKE_INSTALL_DATADIR}/xdg-desktop-portal/portals)
endif()
add_library(portal-presentation STATIC src/presenter.cpp)
target_link_libraries(portal-presentation PUBLIC portal-core Qt6::Quick HolonightFileBrowser::Quick HolonightFileBrowser::PreviewQuick
  PRIVATE portal-wayland HolonightQt::Appearance HolonightQt::Core HolonightQt::Controls)
foreach(target portal-core portal-wayland portal-presentation)
  target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
endforeach()
qt_add_executable(xdg-desktop-portal-holonight src/main.cpp)
set_source_files_properties(qml/AppChooser.qml PROPERTIES QT_RESOURCE_ALIAS AppChooser.qml)
set_source_files_properties(qml/Chooser.qml PROPERTIES QT_RESOURCE_ALIAS Chooser.qml)
qt_add_qml_module(xdg-desktop-portal-holonight URI HolonightPortal VERSION 1.0
  RESOURCE_PREFIX /qt/qml IMPORT_PATH ${CMAKE_CURRENT_BINARY_DIR}/qml ${QML_IMPORT_PATH}
  QML_FILES qml/Chooser.qml qml/AppChooser.qml ${access_qml} NO_IMPORT_SCAN)
target_link_libraries(xdg-desktop-portal-holonight PRIVATE portal-presentation Qt6::QuickControls2)
target_compile_options(xdg-desktop-portal-holonight PRIVATE -Wall -Wextra -Wpedantic)
install(TARGETS xdg-desktop-portal-holonight RUNTIME DESTINATION ${CMAKE_INSTALL_LIBEXECDIR})
configure_file(packaging/org.freedesktop.impl.portal.desktop.holonight.service.in
  org.freedesktop.impl.portal.desktop.holonight.service @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/org.freedesktop.impl.portal.desktop.holonight.service
  DESTINATION ${CMAKE_INSTALL_DATADIR}/dbus-1/services)
configure_file(packaging/xdg-desktop-portal-holonight.service.in xdg-desktop-portal-holonight.service @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/xdg-desktop-portal-holonight.service
  DESTINATION lib/systemd/user)
configure_file(packaging/holonight.portal holonight.portal @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/holonight.portal DESTINATION ${CMAKE_INSTALL_DATADIR}/xdg-desktop-portal/portals)
install(FILES LICENSE LICENSES/GPL-3.0-or-later.txt DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/${PROJECT_NAME})
include(CTest)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()
