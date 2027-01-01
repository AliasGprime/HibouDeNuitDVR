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

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Network WebEngineWidgets)

# Shared with the Windows app: layout model, missing-frame detection, "Performances" widget, IP camera.
set(SHARED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../windows/src")

add_executable(hiboudenuitdvr
  src/main.cpp src/dvr_client.cpp src/video_channel.cpp src/settings.cpp src/settings_dialog.cpp src/camera_dialog.cpp
  src/updater.cpp src/desktop.cpp src/perf_source.cpp src/stream_view.cpp ${SHARED_DIR}/layout.cpp ${SHARED_DIR}/perf.cpp ${SHARED_DIR}/rtsp_client.cpp ${SHARED_DIR}/relay_cameras.cpp
  ${SHARED_DIR}/ptz_client.cpp ${SHARED_DIR}/tapo_client.cpp ${SHARED_DIR}/tapo_panel.cpp src/tapo_sys_linux.cpp)
qt_add_resources(hiboudenuitdvr "icon" PREFIX "/" BASE res FILES res/hiboudenuitdvr.png)

# The player of the streams: the only part that needs Qt WebEngine, a large package that may be missing. It is a separate
# library, carried by the program as a resource and loaded when the first stream is shown.
add_library(hibouplayer MODULE src/stream_player.cpp)
target_compile_definitions(hibouplayer PRIVATE QT_NO_KEYWORDS)
target_include_directories(hibouplayer PRIVATE ../windows/src)
target_compile_options(hibouplayer PRIVATE -Wall -Wextra -fvisibility=hidden)
target_link_libraries(hibouplayer PRIVATE Qt6::WebEngineWidgets)
target_link_options(hibouplayer PRIVATE -s)
add_custom_command(OUTPUT player.so DEPENDS hibouplayer
  COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:hibouplayer> "${CMAKE_CURRENT_BINARY_DIR}/player.so")
qt_add_resources(hiboudenuitdvr "player" PREFIX "/" BASE "${CMAKE_CURRENT_BINARY_DIR}" FILES "${CMAKE_CURRENT_BINARY_DIR}/player.so")
qt_add_resources(hiboudenuitdvr "page" PREFIX "/" BASE ../player FILES ../player/youtube.html ../player/angelcam.html)

target_include_directories(hiboudenuitdvr PRIVATE src ${SHARED_DIR} "${FFMPEG_PREFIX}/include")
target_compile_definitions(hiboudenuitdvr PRIVATE APP_VERSION="${APP_VERSION}" QT_NO_KEYWORDS)
target_compile_options(hiboudenuitdvr PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(hiboudenuitdvr PRIVATE
  Qt6::Widgets Qt6::Network
  "${FFMPEG_PREFIX}/lib/libavcodec.a" "${FFMPEG_PREFIX}/lib/libavutil.a" pthread m ${CMAKE_DL_LIBS})
# FFmpeg is linked in: the program only needs glibc, libstdc++ and Qt 6 from the system.
target_link_options(hiboudenuitdvr PRIVATE -Wl,--as-needed -s)
