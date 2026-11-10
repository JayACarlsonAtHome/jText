cmake_minimum_required(VERSION 3.26)

# Every warning is an error, CMake's own too: dev (AUTHOR_WARNING) and deprecation warnings stop
# the configure. A plain message(WARNING) has no such switch: use FATAL_ERROR/SEND_ERROR instead.
set(CMAKE_SUPPRESS_DEVELOPER_ERRORS FALSE CACHE INTERNAL "")
set(CMAKE_ERROR_DEPRECATED TRUE CACHE INTERNAL "")

project(jText_v002 VERSION 0.1.0 LANGUAGES CXX)

# Format checks, always on: a printf-style call whose arguments do not match its format
# (e.g. a 64-bit value given to %d) is an error, not undefined behaviour at run time.
# Conversion warnings, always on: a value silently narrowed or changing sign (size_t into int,
# int into unsigned, 64-bit into float). -Wsign-conversion makes gcc
# report the signed/unsigned mixes clang's -Wconversion already does.
# Strict warnings, always on, as in jac313: no runtime effect.
# -Wnull-dereference is left out: on gcc 15 it fires only inside libstdc++ <streambuf>.
# -Werror, always on: every warning is a build error, so none can pile up unseen.
add_compile_options(-Werror -Wformat=2 -Wconversion -Wsign-conversion
    -Wall -Wextra -Wpedantic
    -Wshadow -Wnon-virtual-dtor -Wold-style-cast -Wcast-align -Woverloaded-virtual
    -Wimplicit-fallthrough)

# Every warning is an error outside the compiler too:
# - the linker: --fatal-warnings;
# - clang-scan-deps (C++ module scanning): it has no -Werror and ignores the compiler's, so CMake
#   runs it through a wrapper, written here, that fails when it prints anything on stderr (its
#   real output, the dependency file, is stdout). project() bakes the scanner's path into the
#   scan rule (CMAKE_CXX_SCANDEP_SOURCE), so the path is swapped there. A parent project that
#   already swapped it is kept.
add_link_options(-Wl,--fatal-warnings)
if(CMAKE_CXX_COMPILER_CLANG_SCAN_DEPS AND CMAKE_CXX_SCANDEP_SOURCE
   AND NOT CMAKE_CXX_SCANDEP_SOURCE MATCHES "clang-scan-deps-strict")
    set(strict_scan_deps "${CMAKE_BINARY_DIR}/clang-scan-deps-strict")
    file(WRITE "${strict_scan_deps}" "#!/usr/bin/env bash
# Written by CMake: runs ${CMAKE_CXX_COMPILER_CLANG_SCAN_DEPS}; any diagnostic it prints fails the build.
err=\"\$(mktemp)\"
trap 'rm -f \"\$err\"' EXIT
\"${CMAKE_CXX_COMPILER_CLANG_SCAN_DEPS}\" \"\$@\" 2>\"\$err\"
rc=\$?
if [ -s \"\$err\" ]; then
    cat \"\$err\" >&2
    echo 'clang-scan-deps printed a diagnostic: every warning is an error' >&2
    [ \$rc -eq 0 ] && rc=1
fi
exit \$rc
")
    file(CHMOD "${strict_scan_deps}" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE
         GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
    string(REPLACE "\"${CMAKE_CXX_COMPILER_CLANG_SCAN_DEPS}\"" "\"${strict_scan_deps}\""
           CMAKE_CXX_SCANDEP_SOURCE "${CMAKE_CXX_SCANDEP_SOURCE}")
    if(NOT CMAKE_CXX_SCANDEP_SOURCE MATCHES "clang-scan-deps-strict")
        message(FATAL_ERROR "could not route clang-scan-deps through ${strict_scan_deps}")
    endif()
endif()

# jText::jText — in-tree structured-text library.
# Migrated from the legacy sibling jText repo; no sibling checkout needed.
# The compiled core (jtext_core) lives here; the public API is the global
# namespace (::JTextWriter, ...), wrapped under jText::v002 by the umbrella.

# Contracts (src/contracts.hpp): GCC 16 builds with NATIVE C++26 contracts, so JTEXT_PRE/POST/
# ASSERT are contract_assert under the 'enforce' semantic (a violation terminates); other
# compilers keep the macros' runtime checks. -fcontracts on the link line too, or gcc16
# leaves out the default contract-violation handler.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 16)
    add_compile_options(-fcontracts -fcontract-evaluation-semantic=enforce)
    add_link_options(-fcontracts)
endif()

option(JTEXT_BUILD_EXAMPLES "Build example programs" ON)
option(JTEXT_BUILD_TESTS "Build and register tests" ON)
option(JTEXT_BUILD_MODULES "Build jText.v002 C++23 modules" OFF)

# In-tree compiled core (keeps the target name jtext_core so existing consumers,
# e.g. store's jText persistence, link unchanged).
if(NOT TARGET jtext_core)
    add_library(jtext_core STATIC
        jText.cpp
        src/parser/line.cpp
        src/parser/section.cpp
        src/parser/close.cpp
        src/validator/validator.cpp
        src/export/xml_export.cpp
    )
    target_include_directories(jtext_core PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}        # jText.h
        ${CMAKE_CURRENT_SOURCE_DIR}/src    # parser/, validator/
    )
    target_compile_features(jtext_core PUBLIC cxx_std_26)
    set_target_properties(jtext_core PROPERTIES
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
endif()

add_library(jText_v002 INTERFACE)
add_library(jText::jText ALIAS jText_v002)

target_include_directories(jText_v002 INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
    $<INSTALL_INTERFACE:include>
)
target_compile_features(jText_v002 INTERFACE cxx_std_26)
target_link_libraries(jText_v002 INTERFACE jtext_core)

if(JTEXT_BUILD_MODULES)
    # Enable module dependency scanning for this directory tree (incl. the module
    # test). The umbrella root sets this; setting it here too makes a STANDALONE
    # jText module build work.
    set(CMAKE_CXX_SCAN_FOR_MODULES ON)
    # CMake 4 builds a BMI for each target that imports a module (a "synthetic target") with its
    # normal compile line plus this flag. Its clang default, --precompile, stops after the BMI, so
    # CMake's own -c is left unused: clang warns about it when compiling and clang-scan-deps warns
    # when scanning (and ignores -Wno-unused-command-line-argument). -Xclang -emit-module-interface
    # asks the front end for the same BMI while the driver still does a normal -c compile, so
    # neither warns. It is a front-end option, not a driver flag: recheck it on a new clang.
    if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        set(CMAKE_CXX_MODULE_BMI_ONLY_FLAG "-Xclang;-emit-module-interface")
    endif()

    add_library(jtext_v002_module OBJECT)
    add_library(jText::jText_module ALIAS jtext_v002_module)

    # Textual partition modules — include jText.h in the global
    # module fragment, re-export under the namespace, and link the compiled core.
    target_sources(jtext_v002_module
        PUBLIC
            FILE_SET cxx_modules TYPE CXX_MODULES
            BASE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}
            FILES
                modules/jText.v002.core.cppm
                modules/jText.v002.reader.cppm
                modules/jText.v002.writer.cppm
                modules/jText.v002.cppm
    )
    target_link_libraries(jtext_v002_module PUBLIC jText_v002)

    target_compile_features(jtext_v002_module PUBLIC cxx_std_26)
endif()

if(JTEXT_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()

if(JTEXT_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# Standalone-repo CLI tools (jtext_xtox_sql / jtext_from_sql). In the jac313
# umbrella these live at v002/tools/ instead; here they ship with the library.
# enable_testing() above also covers the tool tests registered in tools/.
# Qlite (one SQL API over SQLite, PostgreSQL and MariaDB), brought in from its own
# repository; the tools read databases through it.
add_subdirectory(Qlite)

add_subdirectory(tools)

if(JTEXT_BUILD_MODULES AND JTEXT_BUILD_TESTS)
    add_subdirectory(tests/module)
endif()

message(STATUS "jText::jText configured (in-tree)")