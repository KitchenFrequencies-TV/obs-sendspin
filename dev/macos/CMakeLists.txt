# Local macOS development build without Xcode (Command Line Tools + Ninja are enough).
#
# Builds the plugin against your installed OBS.app, for quick testing only. Release builds use the
# obs-plugintemplate build system in the repository root (Xcode, universal binary, signing).
#
#   cmake -S dev/macos -B dev/macos/build -G Ninja
#   cmake --build dev/macos/build
#
# The bundle ends up at dev/macos/build/obs-sendspin.plugin. OBS sources and Qt 6 headers are
# downloaded once (versions and hashes from buildspec.json) into the build directory.
cmake_minimum_required(VERSION 3.28)

set(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
file(READ "${REPO_ROOT}/buildspec.json" buildspec)
string(JSON plugin_name GET ${buildspec} name)
string(JSON plugin_version GET ${buildspec} version)

project(${plugin_name} VERSION ${plugin_version} LANGUAGES C CXX)

if(NOT APPLE)
  message(FATAL_ERROR "dev/macos is for macOS only; use the presets in the repository root elsewhere")
endif()

set(OBS_APP "/Applications/OBS.app" CACHE PATH "Installed OBS.app to link against")
set(obs_frameworks "${OBS_APP}/Contents/Frameworks")
if(NOT EXISTS "${obs_frameworks}/libobs.framework")
  message(FATAL_ERROR "libobs.framework not found in ${OBS_APP}; set -DOBS_APP=/path/to/OBS.app")
endif()

# Download and unpack one buildspec dependency (hash-verified) into the build directory.
set(deps_dir "${CMAKE_BINARY_DIR}/deps")
function(fetch_dep name file_pattern out_dir)
  string(JSON version GET ${buildspec} dependencies ${name} version)
  string(JSON base_url GET ${buildspec} dependencies ${name} baseUrl)
  string(JSON hash GET ${buildspec} dependencies ${name} hashes macos)
  string(REPLACE "VERSION" "${version}" file "${file_pattern}")
  set(dest "${deps_dir}/${name}-${version}")
  if(NOT EXISTS "${dest}/.done")
    if(name STREQUAL "obs-studio")
      set(url "${base_url}/${file}")
    else()
      set(url "${base_url}/${version}/${file}")
    endif()
    message(STATUS "Downloading ${url}")
    file(DOWNLOAD "${url}" "${deps_dir}/${file}" EXPECTED_HASH SHA256=${hash} STATUS status)
    list(GET status 0 code)
    if(NOT code EQUAL 0)
      message(FATAL_ERROR "Download failed: ${status}")
    endif()
    file(REMOVE_RECURSE "${dest}")
    file(ARCHIVE_EXTRACT INPUT "${deps_dir}/${file}" DESTINATION "${dest}")
    file(REMOVE "${deps_dir}/${file}")
    file(TOUCH "${dest}/.done")
  endif()
  set(${out_dir} "${dest}" PARENT_SCOPE)
endfunction()

fetch_dep(obs-studio "VERSION.tar.gz" obs_dir)
fetch_dep(qt6 "macos-deps-qt6-VERSION-universal.tar.xz" qt_dir)
string(JSON obs_version GET ${buildspec} dependencies obs-studio version)
set(obs_src "${obs_dir}/obs-studio-${obs_version}")

# Qt's CMake asks for AGL, which recent SDKs no longer ship; nothing here uses it.
execute_process(COMMAND xcrun --show-sdk-path OUTPUT_VARIABLE sdk OUTPUT_STRIP_TRAILING_WHITESPACE)
set(WrapOpenGL_AGL "${sdk}/System/Library/Frameworks/OpenGL.framework" CACHE FILEPATH "")
list(APPEND CMAKE_PREFIX_PATH "${qt_dir}")
find_package(Qt6 REQUIRED COMPONENTS Core Widgets Network)

# Never embed rpaths to the downloaded Qt: inside OBS the plugin must use OBS's own Qt.
set(CMAKE_SKIP_BUILD_RPATH ON)

add_subdirectory("${REPO_ROOT}/src/sendspin" sendspin)

configure_file("${REPO_ROOT}/src/plugin-support.c.in" plugin-support.c @ONLY)
file(
  WRITE
  "${CMAKE_BINARY_DIR}/obsconfig/obsconfig.h"
  "#pragma once\n#define OBS_RELEASE_CANDIDATE 0\n#define OBS_BETA 0\n"
)

add_library(${plugin_name} MODULE)
target_sources(
  ${plugin_name}
  PRIVATE
    "${REPO_ROOT}/src/plugin-main.cpp"
    "${REPO_ROOT}/src/settings-dialog.cpp"
    "${CMAKE_BINARY_DIR}/plugin-support.c"
)
target_include_directories(
  ${plugin_name}
  PRIVATE "${REPO_ROOT}/src" "${obs_src}/libobs" "${obs_src}/frontend/api" "${CMAKE_BINARY_DIR}/obsconfig"
)
target_compile_features(${plugin_name} PRIVATE cxx_std_17)
target_link_libraries(
  ${plugin_name}
  PRIVATE sendspin Qt6::Core Qt6::Widgets Qt6::Network "${obs_frameworks}/obs-frontend-api.dylib"
)
target_link_options(${plugin_name} PRIVATE "-F${obs_frameworks}" -framework libobs)

# Same warnings the template enforces, as errors, so CI failures show up locally first.
set(
  strict_warnings
  -Werror
  -Wall
  -Wunused-parameter
  -Wsign-compare
  -Wcomma
  -Wnewline-eof
  -Wrange-loop-analysis
  -Wno-missing-field-initializers
)
target_compile_options(
  ${plugin_name}
  PRIVATE ${strict_warnings} -Wshorten-64-to-32 -Wno-error=shorten-64-to-32 -Wno-quoted-include-in-framework-header
)
target_compile_options(sendspin PRIVATE ${strict_warnings})

set_target_properties(
  ${plugin_name}
  PROPERTIES AUTOMOC ON PREFIX "" BUNDLE TRUE BUNDLE_EXTENSION plugin
)
add_custom_command(
  TARGET ${plugin_name}
  POST_BUILD
  COMMAND
    "${CMAKE_COMMAND}" -E copy_directory "${REPO_ROOT}/data" "$<TARGET_BUNDLE_DIR:${plugin_name}>/Contents/Resources"
)
