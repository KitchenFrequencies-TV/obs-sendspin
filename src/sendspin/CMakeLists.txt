# Core Sendspin server library (no OBS dependency). Used by the plugin and by tools/.
include(FetchContent)

set(USE_TLS OFF CACHE BOOL "" FORCE)
set(USE_ZLIB OFF CACHE BOOL "" FORCE)
FetchContent_Declare(ixwebsocket GIT_REPOSITORY https://github.com/machinezone/IXWebSocket.git GIT_TAG v11.4.6 SYSTEM)
FetchContent_Declare(
  nlohmann_json
  URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
  URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d
  SYSTEM
)
FetchContent_MakeAvailable(ixwebsocket nlohmann_json)

set(_third_party_root "${CMAKE_CURRENT_LIST_DIR}/../../third_party")
add_library(monocypher STATIC "${_third_party_root}/monocypher/monocypher.c")
target_include_directories(monocypher SYSTEM PUBLIC "${_third_party_root}")

# Third-party code is not held to the plugin's warning policy.
foreach(_dep IN ITEMS ixwebsocket monocypher)
  set_target_properties(${_dep} PROPERTIES COMPILE_WARNING_AS_ERROR OFF POSITION_INDEPENDENT_CODE ON)
  target_compile_options(${_dep} PRIVATE $<IF:$<C_COMPILER_ID:MSVC>,/w,-w>)
endforeach()

add_library(sendspin STATIC crypto.cpp noise.cpp server.cpp mdns.cpp)
target_compile_features(sendspin PUBLIC cxx_std_17)
set_target_properties(sendspin PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(sendspin PUBLIC "${CMAKE_CURRENT_LIST_DIR}/..")
target_link_libraries(sendspin PUBLIC ixwebsocket nlohmann_json::nlohmann_json PRIVATE monocypher)
# windows.h (pulled in by IXWebSocket) defines min/max macros that break std::min/std::max.
target_compile_definitions(sendspin PUBLIC $<$<PLATFORM_ID:Windows>:NOMINMAX>)

if(APPLE)
  target_link_libraries(sendspin PUBLIC "-framework Security")
elseif(UNIX)
  find_path(DNS_SD_INCLUDE dns_sd.h)
  find_library(DNS_SD_LIB dns_sd)
  if(DNS_SD_INCLUDE AND DNS_SD_LIB)
    target_compile_definitions(sendspin PRIVATE SENDSPIN_HAVE_DNS_SD)
    target_include_directories(sendspin PRIVATE "${DNS_SD_INCLUDE}")
    target_link_libraries(sendspin PUBLIC "${DNS_SD_LIB}")
  else()
    message(STATUS "dns_sd (avahi-compat) not found: mDNS advertisement disabled")
  endif()
endif()
