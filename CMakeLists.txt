cmake_minimum_required(VERSION 3.16)
project(xvista VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
find_package(PkgConfig REQUIRED)
find_package(nlohmann_json 3.10 REQUIRED)
pkg_check_modules(GTKMM REQUIRED IMPORTED_TARGET gtkmm-4.0>=4.10)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0>=1.22 gstreamer-video-1.0 gstreamer-audio-1.0
    gstreamer-app-1.0)
pkg_check_modules(LCMS REQUIRED IMPORTED_TARGET lcms2)
pkg_check_modules(JPEG REQUIRED IMPORTED_TARGET libjpeg)
pkg_check_modules(ZLIB REQUIRED IMPORTED_TARGET zlib)
include(GNUInstallDirs)

add_library(xvista_core src/Media.cpp src/Settings.cpp src/ImageLoader.cpp src/Metadata.cpp src/VideoPlayer.cpp
    src/Product.cpp src/FormatProbe.cpp)
target_include_directories(xvista_core PUBLIC src)
target_link_libraries(xvista_core PUBLIC nlohmann_json::nlohmann_json PkgConfig::GTKMM PkgConfig::GST
    PRIVATE PkgConfig::LCMS PkgConfig::JPEG PkgConfig::ZLIB ${CMAKE_DL_LIBS})
target_compile_options(xvista_core PRIVATE -Wall -Wextra -Wpedantic)

find_program(GLIB_COMPILE_RESOURCES glib-compile-resources REQUIRED)
file(GLOB XVISTA_ICONS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/data/icons/*.svg")
add_custom_command(
    OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/xvista-resources.c"
    COMMAND "${GLIB_COMPILE_RESOURCES}" "${CMAKE_CURRENT_SOURCE_DIR}/data/xvista.gresource.xml"
        --sourcedir "${CMAKE_CURRENT_SOURCE_DIR}/data" --generate-source
        --target "${CMAKE_CURRENT_BINARY_DIR}/xvista-resources.c"
    DEPENDS data/xvista.gresource.xml data/org.tianwang.xvista.svg data/org.tianwang.xipv.svg data/org.tianwang.xvmp.svg
        ${XVISTA_ICONS}
    VERBATIM)
# The user interface, compiled once and linked into the three products. An object library, because the
# resources register themselves from a constructor that no symbol references, which a static archive would drop.
add_library(xvista_ui OBJECT src/Window.cpp src/ImagePicture.cpp src/HelpWindow.cpp "${CMAKE_CURRENT_BINARY_DIR}/xvista-resources.c")
target_link_libraries(xvista_ui PUBLIC xvista_core)
target_compile_definitions(xvista_ui PUBLIC XVISTA_VERSION="${PROJECT_VERSION}")
target_compile_options(xvista_ui PRIVATE -Wall -Wextra "$<$<COMPILE_LANGUAGE:CXX>:-Wpedantic>")

# One executable per product, in ProductId order (src/Product.h): XVista shows images and videos, XIPV images
# only and XVMP videos only. Only main.cpp and CurrentProduct.cpp are compiled per product.
set(XVISTA_PRODUCTS xvista xipv xvmp)
foreach(target IN LISTS XVISTA_PRODUCTS)
    list(FIND XVISTA_PRODUCTS ${target} index)
    add_executable(${target} src/main.cpp src/CurrentProduct.cpp)
    target_compile_definitions(${target} PRIVATE XVISTA_PRODUCT=${index})
    target_link_libraries(${target} PRIVATE xvista_ui)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    install(TARGETS ${target} RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    install(FILES data/org.tianwang.${target}.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
    install(FILES data/org.tianwang.${target}.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
    install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/${target})
endforeach()
# GNOME Shell only rescans an icon theme when its top directory changes, so a new icon in an existing
# hicolor/scalable/apps stays invisible until the next login. Refresh the theme and desktop database
# (skipped for staged DESTDIR/package builds, whose package manager triggers do this).
install(CODE "
if(\"\$ENV{DESTDIR}\" STREQUAL \"\")
    set(_hicolor \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATADIR}/icons/hicolor\")
    find_program(_icon_cache gtk-update-icon-cache)
    if(EXISTS \"\${_hicolor}/icon-theme.cache\" AND _icon_cache)
        execute_process(COMMAND \"\${_icon_cache}\" -q -f -t \"\${_hicolor}\")
    else()
        file(TOUCH_NOCREATE \"\${_hicolor}\")
    endif()
    find_program(_desktop_database update-desktop-database)
    if(_desktop_database)
        execute_process(COMMAND \"\${_desktop_database}\" -q \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATADIR}/applications\")
    endif()
endif()")

include(CTest)
if(BUILD_TESTING)
    add_executable(xvista_tests tests/Tests.cpp)
    target_link_libraries(xvista_tests PRIVATE xvista_core PkgConfig::LCMS)
    target_compile_options(xvista_tests PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_definitions(xvista_tests PRIVATE XVISTA_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME xvista_tests COMMAND xvista_tests)
    set_tests_properties(xvista_tests PROPERTIES TIMEOUT 60)
endif()
