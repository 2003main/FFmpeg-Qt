cmake_minimum_required(VERSION 3.10)
project(ffplay-qt LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt5 REQUIRED COMPONENTS Widgets)
find_package(PkgConfig REQUIRED)

pkg_check_modules(AVFORMAT    libavformat)
pkg_check_modules(AVCODEC     libavcodec)
pkg_check_modules(AVUTIL      libavutil)
pkg_check_modules(SWSCALE     libswscale)
pkg_check_modules(SWRESAMPLE  libswresample)
pkg_check_modules(SDL2        sdl2)
pkg_check_modules(GST_WEBRTC  gstreamer-webrtc-1.0)
pkg_check_modules(GST_APP     gstreamer-app-1.0)
pkg_check_modules(GST_SDP     gstreamer-sdp-1.0)
pkg_check_modules(GST_BASE    gstreamer-base-1.0)
pkg_check_modules(GST         gstreamer-1.0)
pkg_check_modules(LIBSOUP     libsoup-2.4)
pkg_check_modules(JSON_GLIB   json-glib-1.0)

add_executable(ffplay-qt
    src/main.cpp
    src/play/player.cpp
    src/ui/ui.cpp
    src/webrtc/webrtc_session.cpp
    src/webrtc/whip_session.cpp
)

target_include_directories(ffplay-qt PRIVATE
    src
    ${AVFORMAT_INCLUDE_DIRS}
    ${AVCODEC_INCLUDE_DIRS}
    ${AVUTIL_INCLUDE_DIRS}
    ${SWSCALE_INCLUDE_DIRS}
    ${SWRESAMPLE_INCLUDE_DIRS}
    ${SDL2_INCLUDE_DIRS}
    ${GST_WEBRTC_INCLUDE_DIRS}
    ${GST_APP_INCLUDE_DIRS}
    ${GST_SDP_INCLUDE_DIRS}
    ${GST_BASE_INCLUDE_DIRS}
    ${GST_INCLUDE_DIRS}
    ${LIBSOUP_INCLUDE_DIRS}
    ${JSON_GLIB_INCLUDE_DIRS}
)

target_link_libraries(ffplay-qt PRIVATE
    Qt5::Widgets
    ${AVFORMAT_LIBRARIES}
    ${AVCODEC_LIBRARIES}
    ${AVUTIL_LIBRARIES}
    ${SWSCALE_LIBRARIES}
    ${SWRESAMPLE_LIBRARIES}
    ${SDL2_LIBRARIES}
    ${GST_WEBRTC_LIBRARIES}
    ${GST_APP_LIBRARIES}
    ${GST_SDP_LIBRARIES}
    ${GST_BASE_LIBRARIES}
    ${GST_LIBRARIES}
    ${LIBSOUP_LIBRARIES}
    ${JSON_GLIB_LIBRARIES}
    pthread
    m
)
