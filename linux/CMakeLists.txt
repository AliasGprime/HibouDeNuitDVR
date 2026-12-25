# HibouDeNuitDVR for Linux. Built by build.sh (which first builds the minimal FFmpeg it needs).
cmake_minimum_required(VERSION 3.19)
project(HibouDeNuitDVR LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION" APP_VERSION)
string(STRIP "${APP_VERSION}" APP_VERSION)
if(HIBOU_VERSION)  # test builds only (an older version number, to try the self-update)
  set(APP_VERSION "${HIBOU_VERSION}")
endif()
set(FFMPEG_PREFIX "" CACHE PATH "Static minimal FFmpeg (include/ and lib/libavcodec.a, libavutil.a)")

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Network)

# Shared with the Windows app: layout model, missing-frame detection, "Performances" widget, IP camera.
set(SHARED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../windows/src")

add_executable(hiboudenuitdvr
  src/main.cpp src/dvr_client.cpp src/video_channel.cpp src/settings.cpp src/settings_dialog.cpp
  src/updater.cpp src/desktop.cpp src/perf_source.cpp ${SHARED_DIR}/layout.cpp ${SHARED_DIR}/perf.cpp ${SHARED_DIR}/rtsp_client.cpp
  ${SHARED_DIR}/ptz_client.cpp)
qt_add_resources(hiboudenuitdvr "icon" PREFIX "/" BASE res FILES res/hiboudenuitdvr.png)

target_include_directories(hiboudenuitdvr PRIVATE src ${SHARED_DIR} "${FFMPEG_PREFIX}/include")
target_compile_definitions(hiboudenuitdvr PRIVATE APP_VERSION="${APP_VERSION}" QT_NO_KEYWORDS)
target_compile_options(hiboudenuitdvr PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(hiboudenuitdvr PRIVATE
  Qt6::Widgets Qt6::Network
  "${FFMPEG_PREFIX}/lib/libavcodec.a" "${FFMPEG_PREFIX}/lib/libavutil.a" pthread m ${CMAKE_DL_LIBS})
# FFmpeg is linked in: the program only needs glibc, libstdc++ and Qt 6 from the system.
target_link_options(hiboudenuitdvr PRIVATE -Wl,--as-needed -s)
