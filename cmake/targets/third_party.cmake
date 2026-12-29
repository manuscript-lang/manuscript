# Vendored libraries (see src/third_party/c-libs.lock). Built without the project warning set: the code is not ours.
set(MS_TP ${CMAKE_SOURCE_DIR}/src/third_party)
set(MS_TP_BIN ${CMAKE_BINARY_DIR}/src/third_party)
find_package(Threads REQUIRED)
# macOS runners carry Homebrew copies of some of these libraries in /usr/local/include, which -isystem does not outrank; plain -I does.
if(APPLE)
  set(MS_THIRD_PARTY_SYSTEM "")
else()
  set(MS_THIRD_PARTY_SYSTEM SYSTEM)
endif()

# llhttp: static library only (writes gitignored libllhttp.pc into source tree).
set(LLHTTP_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(LLHTTP_BUILD_STATIC_LIBS ON CACHE BOOL "" FORCE)
add_subdirectory(${MS_TP}/llhttp EXCLUDE_FROM_ALL)
set_target_properties(llhttp_static PROPERTIES SYSTEM ON)
add_library(llhttp ALIAS llhttp_static)
# SSE4.2 header scanning on x86-64 (NEON on arm64 is always on); requires Nehalem (2008) or later.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
  target_compile_options(llhttp_static PRIVATE -msse4.2)
endif()

# PCRE2: 8-bit static library with Unicode properties, no JIT/pcre2grep/tests.
set(BUILD_STATIC_LIBS ON CACHE BOOL "" FORCE)
set(PCRE2_BUILD_PCRE2_8 ON CACHE BOOL "" FORCE)
set(PCRE2_BUILD_PCRE2GREP OFF CACHE BOOL "" FORCE)
set(PCRE2_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(PCRE2_SHOW_REPORT OFF CACHE BOOL "" FORCE)
set(PCRE2_SUPPORT_JIT OFF CACHE BOOL "" FORCE)
set(PCRE2_SUPPORT_UNICODE ON CACHE BOOL "" FORCE)
add_subdirectory(${MS_TP}/pcre2 EXCLUDE_FROM_ALL)
target_compile_definitions(pcre2-8-static PUBLIC PCRE2_CODE_UNIT_WIDTH=8)
set_target_properties(pcre2-8-static PROPERTIES SYSTEM ON)
add_library(pcre2 ALIAS pcre2-8-static)

# zlib: static library only.
set(ZLIB_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(ZLIB_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(ZLIB_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory(${MS_TP}/zlib EXCLUDE_FROM_ALL)
set_target_properties(zlibstatic PROPERTIES SYSTEM ON)
add_library(zlib ALIAS zlibstatic)

# libuv: static library only.
set(LIBUV_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(ENABLE_CLANG_TIDY OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
add_subdirectory(${MS_TP}/libuv EXCLUDE_FROM_ALL)
set_target_properties(uv_a PROPERTIES SYSTEM ON)
add_library(uv ALIAS uv_a)

# nghttp2: static library only.
set(ENABLE_LIB_ONLY ON CACHE BOOL "" FORCE)
set(ENABLE_DOC OFF CACHE BOOL "" FORCE)
set(ENABLE_FAILMALLOC OFF CACHE BOOL "" FORCE)
set(BUILD_STATIC_LIBS ON CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
add_subdirectory(${MS_TP}/nghttp2 EXCLUDE_FROM_ALL)
set_target_properties(nghttp2_static PROPERTIES SYSTEM ON)

# libpsl: static library with built-in DAFSA public suffix list (src/third_party/libpsl_data/suffixes_dafsa.h).
set(PSL_DIR ${MS_TP}/libpsl)
set(PSL_GEN ${MS_TP_BIN}/libpsl_include)
file(STRINGS ${PSL_DIR}/version.txt LIBPSL_VERSION LIMIT_COUNT 1)
string(REPLACE "." ";" PSL_PARTS "${LIBPSL_VERSION}")
list(GET PSL_PARTS 0 LIBPSL_VERSION_MAJOR)
list(GET PSL_PARTS 1 LIBPSL_VERSION_MINOR)
list(GET PSL_PARTS 2 LIBPSL_VERSION_PATCH)
math(EXPR LIBPSL_VERSION_NUMBER "(${LIBPSL_VERSION_MAJOR} << 16) | (${LIBPSL_VERSION_MINOR} << 8) | ${LIBPSL_VERSION_PATCH}" OUTPUT_FORMAT HEXADECIMAL)
set(COPYRIGHT_YEAR 2026)
configure_file(${PSL_DIR}/include/libpsl.h.in ${PSL_GEN}/libpsl.h @ONLY)
add_library(psl_static STATIC ${PSL_DIR}/src/psl.c ${PSL_DIR}/src/lookup_string_in_fixed_set.c)
target_include_directories(psl_static PUBLIC ${PSL_GEN} PRIVATE ${MS_TP}/libpsl_data)
target_compile_definitions(psl_static PUBLIC PSL_STATIC PRIVATE ENABLE_BUILTIN "PACKAGE_VERSION=\"${LIBPSL_VERSION}\"")
set_target_properties(psl_static PROPERTIES SYSTEM ON POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET default)
add_library(psl ALIAS psl_static)

# SQLite: public-domain amalgamation (src/third_party/sqlite/sqlite3.c), static library only.
set(SQLITE_DIR ${MS_TP}/sqlite)
add_library(sqlite3_static STATIC ${SQLITE_DIR}/sqlite3.c)
target_include_directories(sqlite3_static PUBLIC ${SQLITE_DIR})
target_compile_definitions(sqlite3_static PRIVATE
  SQLITE_THREADSAFE=1
  SQLITE_DQS=0
  SQLITE_DEFAULT_MEMSTATUS=0
  SQLITE_OMIT_LOAD_EXTENSION=1
  SQLITE_ENABLE_FTS5=1
  SQLITE_ENABLE_RTREE=1
  SQLITE_ENABLE_MATH_FUNCTIONS=1
  SQLITE_ENABLE_DBSTAT_VTAB=1
  SQLITE_ENABLE_COLUMN_METADATA=1
)
if(UNIX)
  target_compile_definitions(sqlite3_static PRIVATE _POSIX_C_SOURCE=200809L _DEFAULT_SOURCE SQLITE_HAVE_ISNAN=1)
  if(APPLE)
    target_compile_definitions(sqlite3_static PRIVATE _DARWIN_C_SOURCE)
  endif()
endif()
if(NOT MSVC)
  target_compile_options(sqlite3_static PRIVATE -Wno-unused-parameter -Wno-unused-variable -Wno-sign-compare -Wno-implicit-fallthrough)
endif()
set_target_properties(sqlite3_static PROPERTIES SYSTEM ON POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET default)
add_library(sqlite3 ALIAS sqlite3_static)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo" AND DEFINED ENV{MS_CI_TLS_KEY})
  include(MsTlsProducts)
endif()

include(${CMAKE_SOURCE_DIR}/cmake/targets/openssl.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/targets/curl.cmake)

# Check cached products and the vendored source lock offline.
add_test(NAME tls_products COMMAND ${CMAKE_COMMAND} -P "${CMAKE_SOURCE_DIR}/cmake/tests/TlsProducts.cmake")
add_test(NAME third_party_lock
  COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DMODE=verify -P ${CMAKE_SOURCE_DIR}/cmake/FetchCLibs.cmake)
