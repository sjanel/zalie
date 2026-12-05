# zalie_core: everything but the UI - model, variables, snippets, importers, persistence and the HTTP executor.
# It has no dependency on the GUI stack, so it is fully testable headless.

add_library(
  zalie_core STATIC
  src/basics.cpp
  src/bruno-import.cpp
  src/collection.cpp
  src/curl-import.cpp
  src/data-file.cpp
  src/desktop-entry.cpp
  src/encoding.cpp
  src/exchange.cpp
  src/executor.cpp
  src/file-io.cpp
  src/history.cpp
  src/html-query.cpp
  src/html-text.cpp
  src/http-client-setup.cpp
  src/json-format.cpp
  src/json-path.cpp
  src/large-stack-thread.cpp
  src/load-plan.cpp
  src/load-preview.cpp
  src/load-report.cpp
  src/load-runner.cpp
  src/paths.cpp
  src/rate-controller.cpp
  src/persistence.cpp
  src/postman-import.cpp
  src/resolved-request.cpp
  src/settings.cpp
  src/snippets.cpp
  src/string-pool.cpp
  src/syntax.cpp
  src/text-document.cpp
  src/url.cpp
  src/value-generators.cpp
  src/variables.cpp
  src/workspace.cpp)
add_library(zalie::core ALIAS zalie_core)

target_include_directories(zalie_core PUBLIC include)
# aeronet's client, and the internal libraries Zalie builds on directly: aeronet_tech (RawChars, the memory, character
# and number primitives, ObjectArrayPool), aeronet_objects (HTTP token and header helpers) and aeronet_sys (File). Their
# headers and the amc containers are part of the public API.
target_link_libraries(
  zalie_core
  PUBLIC aeronet::aeronet_client aeronet_tech aeronet_objects aeronet_sys amc::amc
  PRIVATE glaze::glaze)
# The HTML and JavaScript modules stay behind the public API of zalie_core (html-query.hpp, the executor).
if(ZALIE_ENABLE_HTML)
  target_link_libraries(zalie_core PRIVATE aeronet::aeronet_html)
  target_compile_definitions(zalie_core PUBLIC ZALIE_ENABLE_HTML)
endif()
if(ZALIE_ENABLE_JS)
  target_link_libraries(zalie_core PRIVATE aeronet::aeronet_web)
  target_compile_definitions(zalie_core PUBLIC ZALIE_ENABLE_JS)
endif()
find_package(Threads REQUIRED)
target_link_libraries(zalie_core PUBLIC Threads::Threads)
zalie_set_target_options(zalie_core)
