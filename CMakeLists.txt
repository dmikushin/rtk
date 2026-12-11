cmake_minimum_required(VERSION 3.24)

# rtk, translated file for file from the Rust sources it replaced (PORTING.md
# records how). Built on its own (`cmake -S . -B build`) or from dario's build
# via add_subdirectory.
project(rtk VERSION 1.3.0 LANGUAGES C CXX)

if(NOT CMAKE_SYSTEM_NAME MATCHES "Linux|Darwin")
  message(FATAL_ERROR "rtk supports Linux and macOS")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)  # RTK_TRY is a GNU statement expression
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

# The tree is the repository root now: `cmake -S . -B build`.
set(RTK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
set(RTK_THIRD_PARTY "${RTK_ROOT}/third_party")
option(RTK_BUILD_TESTS "Build the googletest suite" ON)

foreach(dep pcre2 fmt json tomlplusplus pugixml ftxui utf8proc)
  if(NOT EXISTS "${RTK_THIRD_PARTY}/${dep}/CMakeLists.txt")
    message(FATAL_ERROR "submodule third_party/${dep} missing: run `git submodule update --init --recursive`")
  endif()
endforeach()

# ---- third-party, all static --------------------------------------------------
# RTK_PREBUILT_DEPS points at a build directory of this project whose
# third-party archives are already built; a translation worker configures with
# it so it compiles only its own files instead of the dependencies again.
set(RTK_PREBUILT_DEPS "" CACHE PATH "Reuse the third-party archives of this build directory")
find_package(Threads REQUIRED)
if(RTK_PREBUILT_DEPS)
  function(rtk_imported name archive)
    add_library(${name} STATIC IMPORTED GLOBAL)
    set_target_properties(${name} PROPERTIES IMPORTED_LOCATION "${RTK_PREBUILT_DEPS}/${archive}")
    if(ARGN)
      set_target_properties(${name} PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "${ARGN}")
    endif()
  endfunction()
  rtk_imported(pcre2-8-static pcre2/libpcre2-8.a "${RTK_PREBUILT_DEPS}/pcre2")
  rtk_imported(rtk_fmt fmt/libfmt.a "${RTK_THIRD_PARTY}/fmt/include")
  add_library(fmt::fmt ALIAS rtk_fmt)
  add_library(rtk_json INTERFACE)
  target_include_directories(rtk_json SYSTEM INTERFACE "${RTK_THIRD_PARTY}/json/include")
  add_library(nlohmann_json::nlohmann_json ALIAS rtk_json)
  add_library(rtk_tomlplusplus INTERFACE)
  target_include_directories(rtk_tomlplusplus SYSTEM INTERFACE "${RTK_THIRD_PARTY}/tomlplusplus/include")
  target_compile_definitions(rtk_tomlplusplus INTERFACE TOML_EXCEPTIONS=0)
  rtk_imported(rtk_pugixml librtk_pugixml.a "${RTK_THIRD_PARTY}/pugixml/src")
  rtk_imported(rtk_utf8proc librtk_utf8proc.a "${RTK_THIRD_PARTY}/utf8proc")
  set_target_properties(rtk_utf8proc PROPERTIES INTERFACE_COMPILE_DEFINITIONS UTF8PROC_STATIC)
  rtk_imported(rtk_sqlite librtk_sqlite.a "${RTK_THIRD_PARTY}/sqlite")
  set_target_properties(rtk_sqlite PROPERTIES INTERFACE_LINK_LIBRARIES "Threads::Threads;${CMAKE_DL_LIBS}")
  rtk_imported(rtk_ftxui_screen ftxui/libftxui-screen.a "${RTK_THIRD_PARTY}/ftxui/include")
  rtk_imported(rtk_ftxui_dom ftxui/libftxui-dom.a "${RTK_THIRD_PARTY}/ftxui/include")
  rtk_imported(rtk_ftxui_component ftxui/libftxui-component.a "${RTK_THIRD_PARTY}/ftxui/include")
  set_target_properties(rtk_ftxui_dom PROPERTIES INTERFACE_LINK_LIBRARIES rtk_ftxui_screen)
  set_target_properties(rtk_ftxui_component PROPERTIES INTERFACE_LINK_LIBRARIES "rtk_ftxui_dom;Threads::Threads")
  add_library(ftxui::screen ALIAS rtk_ftxui_screen)
  add_library(ftxui::dom ALIAS rtk_ftxui_dom)
  add_library(ftxui::component ALIAS rtk_ftxui_component)
  rtk_imported(rtk_gtest lib/libgtest.a "${RTK_THIRD_PARTY}/googletest/googletest/include")
  rtk_imported(rtk_gtest_main lib/libgtest_main.a)
  rtk_imported(rtk_gmock lib/libgmock.a "${RTK_THIRD_PARTY}/googletest/googlemock/include")
  set_target_properties(rtk_gtest PROPERTIES INTERFACE_LINK_LIBRARIES Threads::Threads)
  set_target_properties(rtk_gtest_main PROPERTIES INTERFACE_LINK_LIBRARIES rtk_gtest)
  set_target_properties(rtk_gmock PROPERTIES INTERFACE_LINK_LIBRARIES rtk_gtest)
  add_library(GTest::gtest_main ALIAS rtk_gtest_main)
  add_library(GTest::gmock ALIAS rtk_gmock)
else()
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

# PCRE2: 8-bit, Unicode, no JIT (a short-lived process compiles more patterns
# than it runs them often), no tools.
set(PCRE2_BUILD_PCRE2_8 ON CACHE BOOL "" FORCE)
set(PCRE2_BUILD_PCRE2_16 OFF CACHE BOOL "" FORCE)
set(PCRE2_BUILD_PCRE2_32 OFF CACHE BOOL "" FORCE)
set(PCRE2_SUPPORT_JIT OFF CACHE BOOL "" FORCE)
set(PCRE2_SUPPORT_UNICODE ON CACHE BOOL "" FORCE)
set(PCRE2_BUILD_PCRE2GREP OFF CACHE BOOL "" FORCE)
set(PCRE2_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(PCRE2_SUPPORT_LIBZ OFF CACHE BOOL "" FORCE)
set(PCRE2_SUPPORT_LIBBZ2 OFF CACHE BOOL "" FORCE)
set(PCRE2_SUPPORT_LIBEDIT OFF CACHE BOOL "" FORCE)
set(PCRE2_SUPPORT_LIBREADLINE OFF CACHE BOOL "" FORCE)
add_subdirectory("${RTK_THIRD_PARTY}/pcre2" "${CMAKE_CURRENT_BINARY_DIR}/pcre2" EXCLUDE_FROM_ALL)

add_subdirectory("${RTK_THIRD_PARTY}/fmt" "${CMAKE_CURRENT_BINARY_DIR}/fmt" EXCLUDE_FROM_ALL)

set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
set(JSON_Install OFF CACHE BOOL "" FORCE)
add_subdirectory("${RTK_THIRD_PARTY}/json" "${CMAKE_CURRENT_BINARY_DIR}/json" EXCLUDE_FROM_ALL)

add_library(rtk_tomlplusplus INTERFACE)
target_include_directories(rtk_tomlplusplus SYSTEM INTERFACE "${RTK_THIRD_PARTY}/tomlplusplus/include")
target_compile_definitions(rtk_tomlplusplus INTERFACE TOML_EXCEPTIONS=0)

add_library(rtk_pugixml STATIC "${RTK_THIRD_PARTY}/pugixml/src/pugixml.cpp")
target_include_directories(rtk_pugixml SYSTEM PUBLIC "${RTK_THIRD_PARTY}/pugixml/src")

set(FTXUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(FTXUI_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(FTXUI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(FTXUI_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(FTXUI_QUIET ON CACHE BOOL "" FORCE)
add_subdirectory("${RTK_THIRD_PARTY}/ftxui" "${CMAKE_CURRENT_BINARY_DIR}/ftxui" EXCLUDE_FROM_ALL)

add_library(rtk_utf8proc STATIC "${RTK_THIRD_PARTY}/utf8proc/utf8proc.c")
target_include_directories(rtk_utf8proc SYSTEM PUBLIC "${RTK_THIRD_PARTY}/utf8proc")
target_compile_definitions(rtk_utf8proc PUBLIC UTF8PROC_STATIC)

# SQLite: the amalgamation and the compile options rusqlite's `bundled`
# feature used (libsqlite3-sys 0.40.0 build.rs), so the databases rtk writes
# are the ones the Rust build wrote.
add_library(rtk_sqlite STATIC "${RTK_THIRD_PARTY}/sqlite/sqlite3.c")
target_include_directories(rtk_sqlite SYSTEM PUBLIC "${RTK_THIRD_PARTY}/sqlite")
target_compile_definitions(rtk_sqlite PRIVATE
  SQLITE_CORE SQLITE_DEFAULT_FOREIGN_KEYS=1 SQLITE_ENABLE_API_ARMOR SQLITE_ENABLE_COLUMN_METADATA
  SQLITE_ENABLE_DBSTAT_VTAB SQLITE_ENABLE_FTS3 SQLITE_ENABLE_FTS3_PARENTHESIS SQLITE_ENABLE_FTS5
  SQLITE_ENABLE_JSON1 SQLITE_ENABLE_LOAD_EXTENSION=1 SQLITE_ENABLE_RTREE SQLITE_ENABLE_STAT4
  SQLITE_SOUNDEX SQLITE_THREADSAFE=1 SQLITE_USE_URI HAVE_USLEEP=1 HAVE_ISNAN HAVE_LOCALTIME_R
  _POSIX_THREAD_SAFE_FUNCTIONS)
target_link_libraries(rtk_sqlite PUBLIC Threads::Threads ${CMAKE_DL_LIBS})

endif()

find_package(ZLIB REQUIRED)

# ---- rtk ------------------------------------------------------------------------
# Every translated source. Globbed, because translation runs in parallel and a
# shared list would be every worker's merge conflict; main.cpp is the binary's.
#
# RTK_ONLY / RTK_ONLY_TESTS (globs relative to cpp/, ';'-separated) restrict a
# build to the files one translation needs, so a worker is not blocked by
# another's half-written file: -DRTK_ONLY="src/compat/*.cpp" -DRTK_ONLY_TESTS="test/compat/str_test.cpp"
set(RTK_ONLY "" CACHE STRING "Compile only these sources (globs relative to cpp/)")
set(RTK_ONLY_TESTS "" CACHE STRING "Compile only these tests (globs relative to cpp/)")
function(rtk_glob out default_glob only)
  if(only)
    set(globs "")
    foreach(g IN LISTS only)
      list(APPEND globs "${CMAKE_CURRENT_SOURCE_DIR}/${g}")
    endforeach()
  else()
    set(globs "${CMAKE_CURRENT_SOURCE_DIR}/${default_glob}")
  endif()
  file(GLOB_RECURSE files CONFIGURE_DEPENDS ${globs})
  set(${out} ${files} PARENT_SCOPE)
endfunction()
rtk_glob(RTK_SOURCES "src/*.cpp" "${RTK_ONLY}")
list(REMOVE_ITEM RTK_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp")

# build.rs's job: the built-in TOML filters, embedded.
set(RTK_FILTERS_CPP "${CMAKE_CURRENT_BINARY_DIR}/generated/builtin_filters.cpp")
file(GLOB RTK_FILTER_FILES CONFIGURE_DEPENDS "${RTK_ROOT}/src/filters/*.toml")
add_custom_command(OUTPUT "${RTK_FILTERS_CPP}"
  COMMAND ${CMAKE_COMMAND} -DFILTERS_DIR=${RTK_ROOT}/src/filters -DOUT=${RTK_FILTERS_CPP}
          -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_filters.cmake"
  DEPENDS ${RTK_FILTER_FILES} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_filters.cmake"
  COMMENT "Embedding src/filters/*.toml")
if(NOT RTK_ONLY OR "src/core/toml_filter.cpp" IN_LIST RTK_ONLY)
  list(APPEND RTK_SOURCES "${RTK_FILTERS_CPP}")
endif()

function(rtk_configure_target target)
  target_include_directories(${target} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(${target} PUBLIC pcre2-8-static fmt::fmt nlohmann_json::nlohmann_json
    rtk_tomlplusplus rtk_pugixml rtk_utf8proc rtk_sqlite ZLIB::ZLIB
    ftxui::screen ftxui::dom ftxui::component Threads::Threads)
  target_compile_definitions(${target} PUBLIC PCRE2_CODE_UNIT_WIDTH=8 PCRE2_STATIC)
  target_compile_options(${target} PRIVATE -Wall -Wextra -Wno-unused-parameter)
endfunction()

# A restricted (worker) build reuses the compat layer prebuilt in
# RTK_PREBUILT_DEPS (librtk_compat_test.a, built there once with RTK_TEST) and
# builds no non-test library: every worker compiling compat twice over was most
# of the machine's load.
set(RTK_PREBUILT_COMPAT "")
if(RTK_ONLY AND RTK_PREBUILT_DEPS AND EXISTS "${RTK_PREBUILT_DEPS}/librtk_compat_test.a")
  set(RTK_PREBUILT_COMPAT "${RTK_PREBUILT_DEPS}/librtk_compat_test.a")
  list(FILTER RTK_SOURCES EXCLUDE REGEX "/src/compat/[^/]*\\.cpp$")
endif()

# The library as the binary uses it.
if(NOT RTK_ONLY)
  add_library(rtk_lib STATIC ${RTK_SOURCES})
  rtk_configure_target(rtk_lib)
endif()

# The compat layer alone, test flavour: what RTK_PREBUILT_COMPAT points at.
file(GLOB RTK_COMPAT_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/compat/*.cpp")
add_library(rtk_compat_test STATIC EXCLUDE_FROM_ALL ${RTK_COMPAT_SOURCES})
rtk_configure_target(rtk_compat_test)
target_compile_definitions(rtk_compat_test PUBLIC RTK_TEST=1)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp" AND NOT RTK_ONLY)
  add_executable(rtk "${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp")
  target_link_libraries(rtk PRIVATE rtk_lib)
endif()

# ---- tests ----------------------------------------------------------------------
# The Rust sources redirect environment and user-directory reads under
# `cfg(test)`; the C++ equivalent is RTK_TEST, so the tests link their own build
# of the library rather than the one the binary ships.
if(RTK_BUILD_TESTS)
  if(NOT TARGET GTest::gtest_main)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    add_subdirectory("${RTK_THIRD_PARTY}/googletest" "${CMAKE_CURRENT_BINARY_DIR}/googletest" EXCLUDE_FROM_ALL)
  endif()
  add_library(rtk_lib_test STATIC ${RTK_SOURCES})
  rtk_configure_target(rtk_lib_test)
  target_compile_definitions(rtk_lib_test PUBLIC RTK_TEST=1)
  if(RTK_PREBUILT_COMPAT)
    # An imported target that carries the third-party libraries after itself,
    # so the static link resolves compat's references to fmt, utf8proc, ...
    add_library(rtk_compat_prebuilt STATIC IMPORTED)
    set_target_properties(rtk_compat_prebuilt PROPERTIES IMPORTED_LOCATION "${RTK_PREBUILT_COMPAT}"
      INTERFACE_LINK_LIBRARIES "pcre2-8-static;fmt::fmt;rtk_utf8proc;rtk_sqlite;ZLIB::ZLIB;Threads::Threads")
    target_link_libraries(rtk_lib_test PUBLIC rtk_compat_prebuilt)
  endif()
  target_compile_definitions(rtk_lib_test PUBLIC RTK_SOURCE_ROOT="${RTK_ROOT}")
  # Where this build's rtk binary lands, for core::test_isolation's
  # `rtk_command()`: cargo hands an integration test `CARGO_BIN_EXE_rtk`, and
  # the `rtk` target above has no equivalent the test can read. Named whether
  # or not the target exists — a restricted (RTK_ONLY) build has no binary, and
  # `rtk_binary_is_built()` then answers false and the spawn tests skip.
  if(TARGET rtk)
    target_compile_definitions(rtk_lib_test PUBLIC RTK_BINARY_PATH="$<TARGET_FILE:rtk>")
  else()
    target_compile_definitions(rtk_lib_test PUBLIC RTK_BINARY_PATH="${CMAKE_CURRENT_BINARY_DIR}/rtk")
  endif()

  # Test support: fixture.cpp always; the rest of test/support/ (module
  # specific, e.g. arg_tokenizer_frozen.cpp) only in an unrestricted build or
  # when RTK_ONLY_TESTS names it, so one module's support file cannot break
  # another worker's restricted build.
  rtk_glob(RTK_TEST_SOURCES "test/*_test.cpp" "${RTK_ONLY_TESTS}")
  if(RTK_ONLY_TESTS)
    list(APPEND RTK_TEST_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/test/support/fixture.cpp")
  else()
    file(GLOB_RECURSE RTK_TEST_SUPPORT CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/test/support/*.cpp")
    list(APPEND RTK_TEST_SOURCES ${RTK_TEST_SUPPORT})
  endif()
  list(REMOVE_DUPLICATES RTK_TEST_SOURCES)
  add_executable(rtk_tests ${RTK_TEST_SOURCES})
  target_link_libraries(rtk_tests PRIVATE rtk_lib_test GTest::gtest_main GTest::gmock)
  target_include_directories(rtk_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/test")
  # The integration tests spawn this build's rtk (RTK_BINARY_PATH), so the
  # binary must exist before they run.
  if(TARGET rtk)
    add_dependencies(rtk_tests rtk)
  endif()
  target_compile_options(rtk_tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
  include(GoogleTest)
  gtest_discover_tests(rtk_tests DISCOVERY_MODE PRE_TEST)
endif()
