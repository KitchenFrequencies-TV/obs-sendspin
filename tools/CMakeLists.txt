# Standalone build of the core library + test server. Needs no OBS, Qt or Xcode:
#   cmake -S tools -B tools/build -G Ninja && cmake --build tools/build
cmake_minimum_required(VERSION 3.25)
project(sendspin-tools LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

add_subdirectory(../src/sendspin sendspin)

add_executable(sendspin-test-server test_server.cpp)
target_link_libraries(sendspin-test-server PRIVATE sendspin)
if(NOT MSVC)
  # Mirror the plugin's strictness so warnings show up here first.
  target_compile_options(
    sendspin
    PRIVATE -Wall -Wextra -Wsign-compare $<$<CXX_COMPILER_ID:Clang,AppleClang>:-Wshorten-64-to-32 -Wcomma>
  )
endif()
