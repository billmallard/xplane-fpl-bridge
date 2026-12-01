# SPDX-License-Identifier: Apache-2.0
#
# Tests build anywhere with a C compiler. The plugin needs the X-Plane SDK:
#   python tools/fetch_sdk.py sdk
#   cmake -S . -B build -DXPSDK=<repo>/sdk/SDK
#   cmake --build build --config Release
#   ctest --test-dir build -C Release --output-on-failure
# The plugin lands in build/xplane-fpl-bridge/64/{win,mac,lin}.xpl.

cmake_minimum_required(VERSION 3.12)
project(xplane_fpl_bridge C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(MSVC)
  add_compile_options(/W3)
  # Static CRT, so the plugin needs no Visual C++ runtime of its own. Spelled out
  # rather than CMAKE_MSVC_RUNTIME_LIBRARY, which needs CMake 3.15.
  foreach(v CMAKE_C_FLAGS_RELEASE CMAKE_C_FLAGS_DEBUG CMAKE_C_FLAGS_RELWITHDEBINFO CMAKE_C_FLAGS_MINSIZEREL)
    string(REPLACE "/MD" "/MT" ${v} "${${v}}")
  endforeach()
else()
  add_compile_options(-Wall -Wextra -Wno-unused-parameter)
endif()

add_library(fplb_core STATIC src/core.c src/json.c src/net.c)
target_include_directories(fplb_core PUBLIC src)
set_target_properties(fplb_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(WIN32)
  target_link_libraries(fplb_core PUBLIC ws2_32)
endif()

option(FPLB_TESTS "Build the tests" ON)
if(FPLB_TESTS)
  enable_testing()
  foreach(t test_json test_core test_net)
    add_executable(${t} tests/${t}.c)
    target_link_libraries(${t} PRIVATE fplb_core)
    add_test(NAME ${t} COMMAND ${t})
  endforeach()
  set_tests_properties(test_net PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
endif()

set(XPSDK "" CACHE PATH "X-Plane SDK root: the folder holding CHeaders and Libraries")
if(XPSDK)
  add_library(xplane_fpl_bridge MODULE src/plugin.c)
  target_link_libraries(xplane_fpl_bridge PRIVATE fplb_core)
  target_include_directories(xplane_fpl_bridge PRIVATE "${XPSDK}/CHeaders/XPLM")
  # Only APIs every supported X-Plane has are linked. The XPLM410 flight plan
  # calls are found at run time (src/plugin.c), so XPLM410 is not defined.
  target_compile_definitions(xplane_fpl_bridge PRIVATE
    XPLM200=1 XPLM210=1 XPLM300=1 XPLM301=1 XPLM302=1 XPLM303=1 XPLM400=1)
  set(out_dir "${CMAKE_BINARY_DIR}/xplane-fpl-bridge/64")
  # a generator expression keeps multi-config generators out of a Release/ subdir
  set_target_properties(xplane_fpl_bridge PROPERTIES
    PREFIX "" SUFFIX ".xpl"
    LIBRARY_OUTPUT_DIRECTORY "$<1:${out_dir}>"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/implib"
    C_VISIBILITY_PRESET hidden)
  if(WIN32)
    target_compile_definitions(xplane_fpl_bridge PRIVATE IBM=1 APL=0 LIN=0)
    target_link_libraries(xplane_fpl_bridge PRIVATE "${XPSDK}/Libraries/Win/XPLM_64.lib")
    set_target_properties(xplane_fpl_bridge PROPERTIES OUTPUT_NAME win LINK_FLAGS "/MANIFEST:NO")
  elseif(APPLE)
    target_compile_definitions(xplane_fpl_bridge PRIVATE APL=1 IBM=0 LIN=0)
    # XPLM resolves when X-Plane loads the plugin, as on Linux. Linking the SDK's
    # framework fails anyway: zip extraction turns its symlinks into text files.
    target_link_libraries(xplane_fpl_bridge PRIVATE "-undefined dynamic_lookup")
    set_target_properties(xplane_fpl_bridge PROPERTIES OUTPUT_NAME mac)
  else()
    # Linux: XPLM symbols resolve when X-Plane loads the plugin; nothing to link.
    target_compile_definitions(xplane_fpl_bridge PRIVATE LIN=1 IBM=0 APL=0)
    set_target_properties(xplane_fpl_bridge PROPERTIES OUTPUT_NAME lin)
  endif()
endif()
