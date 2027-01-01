# The user's own DVR (Linux, no desktop). Built by build.sh; needs nothing but a C++17 compiler.
cmake_minimum_required(VERSION 3.16)
project(hibou-dvr LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION" APP_VERSION)
string(STRIP "${APP_VERSION}" APP_VERSION)

# The connection to the cameras is the one of the viewers.
set(SHARED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../windows/src")
find_package(Threads REQUIRED)
add_library(relay STATIC src/config.cpp src/stream.cpp src/rtsp_server.cpp ${SHARED_DIR}/rtsp_client.cpp)
target_include_directories(relay PUBLIC src ${SHARED_DIR})
target_compile_options(relay PUBLIC -Wall -Wextra)
target_link_libraries(relay PUBLIC Threads::Threads)

add_executable(hibou-dvr src/main.cpp)
target_compile_definitions(hibou-dvr PRIVATE APP_VERSION="${APP_VERSION}")
target_link_libraries(hibou-dvr PRIVATE relay)
target_link_options(hibou-dvr PRIVATE -static-libstdc++ -static-libgcc)

# Plays the part of a viewer, with the same code as the real ones (see tests/essais.py).
add_executable(faux-client tests/faux_client.cpp)
target_link_libraries(faux-client PRIVATE relay)
