# Third-party dependencies, all pinned to an exact archive + SHA-256 and fetched with FetchContent.
#
# Any of them can be redirected to a local checkout with the standard FetchContent override, for instance
#   -D FETCHCONTENT_SOURCE_DIR_AERONET=/path/to/aeronet
# which is handy to develop Zalie and aeronet side by side.

include(FetchContent)

# Zalie ships as a single self-contained executable: every fetched dependency is a static library (zlib-ng and brotli
# would default to shared ones).
set(BUILD_SHARED_LIBS
    OFF
    CACHE BOOL "Build shared libraries (Zalie links its dependencies statically)")
# Third-party code is not ours to lint: keep their warnings out of our builds.
set(FETCHCONTENT_QUIET ON)

# ---------------------------------------------------------------------------
# aeronet - HTTP/1.1 + HTTP/2 client (and the server, for the integration tests only)
# ---------------------------------------------------------------------------
set(ZALIE_AERONET_URL
    "https://github.com/sjanel/aeronet/archive/refs/tags/v1.8.0.tar.gz"
    CACHE STRING "aeronet source archive")
set(ZALIE_AERONET_SHA256
    "45e159129352b14dd1975b32a697d58da1020dba3dcd74db00c62f5afc96ab0d"
    CACHE STRING "aeronet source archive SHA-256")

set(AERONET_ENABLE_HTTP_CLIENT ON)
# The server is only needed by the integration tests (they spin up a local aeronet server).
set(AERONET_ENABLE_HTTP_SERVER ${ZALIE_BUILD_TESTS})
set(AERONET_ENABLE_ASYNC_HANDLERS OFF)
set(AERONET_ENABLE_WEBSOCKET OFF)
set(AERONET_ENABLE_HTTP2 ${ZALIE_ENABLE_HTTP2})
set(AERONET_ENABLE_OPENSSL ${ZALIE_ENABLE_TLS})
set(AERONET_ENABLE_ZLIB ${ZALIE_ENABLE_COMPRESSION})
set(AERONET_ENABLE_ZSTD ${ZALIE_ENABLE_COMPRESSION})
set(AERONET_ENABLE_BROTLI ${ZALIE_ENABLE_COMPRESSION})
set(AERONET_ENABLE_SPDLOG OFF)
set(AERONET_ENABLE_OPENTELEMETRY OFF)
set(AERONET_ENABLE_PROTOBUF OFF)
set(AERONET_ENABLE_HTML ${ZALIE_ENABLE_HTML})
set(AERONET_ENABLE_JS ${ZALIE_ENABLE_JS})
set(AERONET_ENABLE_GLAZE OFF)
set(AERONET_ENABLE_JWT OFF)
set(AERONET_BUILD_TESTS OFF)
set(AERONET_BUILD_EXAMPLES OFF)
set(AERONET_BUILD_BENCHMARKS OFF)
set(AERONET_INSTALL OFF)
set(AERONET_UNITY_BUILD ON)

FetchContent_Declare(
  aeronet
  URL "${ZALIE_AERONET_URL}"
  URL_HASH SHA256=${ZALIE_AERONET_SHA256}
  EXCLUDE_FROM_ALL SYSTEM)

# ---------------------------------------------------------------------------
# amc - containers (vector, SmallVector, FlatSet, hash maps and sets), header-only
# ---------------------------------------------------------------------------
# aeronet fetches amc itself, at an older version: the first declaration of a dependency wins, so this one, before
# aeronet is made available, gives both projects amc 2.9.0 (its hash maps and sets).
FetchContent_Declare(
  amadeusamc
  URL "https://github.com/AmadeusITGroup/amc/archive/refs/tags/v2.9.0.tar.gz"
  URL_HASH SHA256=597c7eedf60d08bd3f5be50d6748517667943f160d9d01a1ce51e63e60b8764f
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  EXCLUDE_FROM_ALL SYSTEM)

# ---------------------------------------------------------------------------
# glaze - JSON reflection used for the collection / settings files
# ---------------------------------------------------------------------------
set(glaze_DEVELOPER_MODE OFF)
set(glaze_ENABLE_FUZZING OFF)
FetchContent_Declare(
  glaze
  URL "https://github.com/stephenberry/glaze/archive/refs/tags/v9.1.0.tar.gz"
  URL_HASH SHA256=55f8a675397c505f9bee6c160e1c26b0085868f185d04d7a7727531fdbff4bd4
  EXCLUDE_FROM_ALL SYSTEM)

# zstd (fetched by aeronet) enables the ASM language: CMake 4.1+ asks whether MSVC is an assembler for it (policy
# CMP0194). Keep the answer of the older versions, without their developer warning: zstd builds no assembly with MSVC.
set(CMAKE_POLICY_DEFAULT_CMP0194 OLD)

FetchContent_MakeAvailable(aeronet glaze)

# zstd already has the assembler option of ProjectSettings.cmake in its own CMAKE_C_FLAGS: a second copy would be a
# mismatch for GCC's LTO plugin too.
if(ZALIE_LTO_ASSEMBLER_OPTION AND TARGET libzstd_static)
  get_target_property(ZALIE_ZSTD_OPTIONS libzstd_static COMPILE_OPTIONS)
  list(REMOVE_ITEM ZALIE_ZSTD_OPTIONS "${ZALIE_LTO_ASSEMBLER_OPTION}")
  set_target_properties(libzstd_static PROPERTIES COMPILE_OPTIONS "${ZALIE_ZSTD_OPTIONS}")
endif()

if(NOT TARGET aeronet::aeronet_client)
  add_library(aeronet::aeronet_client ALIAS aeronet_client)
endif()
if(ZALIE_ENABLE_HTML AND NOT TARGET aeronet::aeronet_html)
  add_library(aeronet::aeronet_html ALIAS aeronet_html)
endif()
if(ZALIE_ENABLE_JS AND NOT TARGET aeronet::aeronet_web)
  add_library(aeronet::aeronet_web ALIAS aeronet_web)
endif()
if(ZALIE_BUILD_TESTS AND NOT TARGET aeronet::aeronet_server)
  add_library(aeronet::aeronet_server ALIAS aeronet_server)
endif()

# ---------------------------------------------------------------------------
# GUI stack: Dear ImGui + GLFW + stb (image decoding / encoding)
# ---------------------------------------------------------------------------
if(ZALIE_BUILD_APP)
  FetchContent_Declare(
    imgui
    URL "https://github.com/ocornut/imgui/archive/refs/tags/v1.93.1.tar.gz"
    URL_HASH SHA256=ab054563b427b32d3096a1bd975813d355aaabecfeb537f13cfda9d1dedfe2af)

  set(GLFW_BUILD_DOCS OFF)
  set(GLFW_BUILD_TESTS OFF)
  set(GLFW_BUILD_EXAMPLES OFF)
  set(GLFW_INSTALL OFF)
  set(GLFW_BUILD_WAYLAND ${ZALIE_GLFW_WAYLAND})
  FetchContent_Declare(
    glfw
    URL "https://github.com/glfw/glfw/archive/refs/tags/3.5.1.tar.gz"
    URL_HASH SHA256=5234f4f29473e9a06bc7847d8371858dd135d38466eeeaa652fdc9f8f9ff0c20
    EXCLUDE_FROM_ALL SYSTEM)

  FetchContent_Declare(
    stb
    URL "https://github.com/nothings/stb/archive/6b5799bae8a1fe3792691ef4b72ae26434c3e799.tar.gz"
    URL_HASH SHA256=87e9ecd2d2e0cb8fa35bf5a93ea6ca3999595ea4f0a4738ed1aac0a34cbd4da9)

  FetchContent_MakeAvailable(imgui glfw stb)

  # Dear ImGui core (no platform / renderer backend: those live in the app, so the UI can run headless in tests).
  add_library(
    zalie_imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp ${imgui_SOURCE_DIR}/imgui_draw.cpp ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp ${imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ui/src/imgui-assert.cpp)
  target_include_directories(zalie_imgui SYSTEM PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/misc/cpp)
  target_include_directories(zalie_imgui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/ui/include)
  target_compile_definitions(zalie_imgui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS
                                                IMGUI_USER_CONFIG="zalie/ui/imconfig-zalie.hpp")
  set_target_properties(zalie_imgui PROPERTIES POSITION_INDEPENDENT_CODE ON)
  if(ZALIE_BUILD_TESTS)
    # With its tests, Zalie builds Dear ImGui with the hooks of its test engine: every item laid out is reported with
    # its identifier, rectangle and label, which is how the headless tests find a widget and click it. The hooks do
    # nothing unless a test asks for them, and a build without tests (as the release preset) does not have them.
    target_sources(zalie_imgui PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests/ui/imgui-test-hooks.cpp)
    target_compile_definitions(zalie_imgui PUBLIC IMGUI_ENABLE_TEST_ENGINE)
  endif()

  # stb_image (PNG / JPEG / GIF / BMP decoding) and stb_image_write (PNG screenshots).
  add_library(zalie_stb STATIC ${CMAKE_CURRENT_SOURCE_DIR}/src/ui/src/stb-impl.cpp)
  target_include_directories(zalie_stb SYSTEM PUBLIC ${stb_SOURCE_DIR})
endif()

# ---------------------------------------------------------------------------
# GoogleTest
# ---------------------------------------------------------------------------
if(ZALIE_BUILD_TESTS)
  set(gtest_force_shared_crt ON)
  set(INSTALL_GTEST OFF)
  set(BUILD_GMOCK OFF)
  FetchContent_Declare(
    googletest
    URL "https://github.com/google/googletest/archive/refs/tags/v1.18.0.tar.gz"
    URL_HASH SHA256=6e3191c1455468b3fc35a417fb565c1c5071aee1b7e7f85e30cf48a98d37d8b5
    EXCLUDE_FROM_ALL SYSTEM)
  FetchContent_MakeAvailable(googletest)
endif()
