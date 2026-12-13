# One implementation per OS family; the posix files branch on __APPLE__ for macOS constants.
if(WIN32)
  set(MS_OS_DIR windows)
else()
  set(MS_OS_DIR posix)
endif()
file(GLOB ms_sys_os CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/runtime/sys/${MS_OS_DIR}/*.c")
ms_library(ms_sys runtime/sys
  SOURCES
    ${ms_sys_os} thread.c
  LINK ms_abi ms_base uv)

ms_executable(standard_fds_unit runtime/sys SOURCES standard_fds_unit.c LINK ms_sys)
add_test(NAME sys_standard_fds COMMAND standard_fds_unit)

ms_library(ms_io runtime/io
  SOURCES
    reactor.c io_services.c
  LINK ms_abi ms_base ms_sys uv)

ms_library(ms_core runtime/core
  SOURCES
    alloc.c context.c queue.c frames.c isolate.c unwind.c fault.c
    park.c task.c promise.c promise_end.c
    promise_wait.c group.c pipe.c shared.c
  LINK ms_sys ms_io ms_base uv)
# Tasks, promises and the queue call each other on every start and wait: they compile as one unit so those calls
# inline. The other core files stay separate, so a file-local name there never meets one here.
set(ms_core_hot queue.c park.c task.c promise.c promise_end.c promise_wait.c
    group.c isolate.c unwind.c)
list(TRANSFORM ms_core_hot PREPEND "${CMAKE_SOURCE_DIR}/src/runtime/core/")
set_target_properties(ms_core PROPERTIES UNITY_BUILD ON UNITY_BUILD_MODE GROUP)
set_source_files_properties(${ms_core_hot} PROPERTIES UNITY_GROUP scheduling)

# Embedded Unicode 17.0.0 property/case/normalization blob (src/runtime/core/ucd.bin).
set(ucd_c ${MS_GEN}/ucd.c)
add_custom_command(
  OUTPUT ${ucd_c}
  COMMAND ${CMAKE_COMMAND} -DINPUT=${CMAKE_SOURCE_DIR}/src/runtime/core/ucd.bin -DOUTPUT=${ucd_c} -DSYMBOL=ms_ucd
          -P ${CMAKE_SOURCE_DIR}/cmake/EmbedBlob.cmake
  DEPENDS ${CMAKE_SOURCE_DIR}/src/runtime/core/ucd.bin ${CMAKE_SOURCE_DIR}/cmake/EmbedBlob.cmake
  COMMENT "Embedding ucd.bin")

# Value natives of the runtime core: strings, bytes, lists, maps, numbers and text formatting.
ms_library(ms_values runtime/core
  SOURCES
    list.c map.c string.c string_text.c ${ucd_c}
  LINK ms_base)

# The C library's allocator on the runtime heap: a program has one allocator (runtime/sys/malloc_override.c).
# Symbols on Linux and Windows, a registered zone on macOS (design/proposals/one-allocator.md).
set(ms_malloc_lib "")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR WIN32)
  ms_library(ms_malloc runtime/sys SOURCES malloc_override.c LINK ms_base)
  set(ms_malloc_lib ms_malloc)
elseif(APPLE)
  ms_library(ms_malloc runtime/sys SOURCES malloc_zone_macos.c LINK ms_base)
  set(ms_malloc_lib ms_malloc)
endif()

# The process entry: msrt_start, the arguments, the exit and stop hooks.
ms_library(ms_entry runtime/entry
  SOURCES
    start.c
  LINK ms_abi ms_base ms_sys ms_io ms_core ms_malloc uv)


# Embedded HTML5 entity table (html_entities.bin) and Unicode property/width table (ucd_props.bin).
set(html_entities_c ${MS_GEN}/html_entities.c)
add_custom_command(
  OUTPUT ${html_entities_c}
  COMMAND ${CMAKE_COMMAND} -DINPUT=${CMAKE_SOURCE_DIR}/src/runtime/std/html_entities.bin -DOUTPUT=${html_entities_c} -DSYMBOL=ms_html_entities
          -P ${CMAKE_SOURCE_DIR}/cmake/EmbedBlob.cmake
  DEPENDS ${CMAKE_SOURCE_DIR}/src/runtime/std/html_entities.bin ${CMAKE_SOURCE_DIR}/cmake/EmbedBlob.cmake
  COMMENT "Embedding html_entities.bin")
set(ucd_props_c ${MS_GEN}/ucd_props.c)
add_custom_command(
  OUTPUT ${ucd_props_c}
  COMMAND ${CMAKE_COMMAND} -DINPUT=${CMAKE_SOURCE_DIR}/src/runtime/std/ucd_props.bin -DOUTPUT=${ucd_props_c} -DSYMBOL=ms_ucd_props
          -P ${CMAKE_SOURCE_DIR}/cmake/EmbedBlob.cmake
  DEPENDS ${CMAKE_SOURCE_DIR}/src/runtime/std/ucd_props.bin ${CMAKE_SOURCE_DIR}/cmake/EmbedBlob.cmake
  COMMENT "Embedding ucd_props.bin")

# Natives of the standard library modules, built on base and the vendored libraries.
ms_library(ms_std_text runtime/std
  SOURCES
    shape.c regex.c err_text.c ${html_entities_c} ${ucd_props_c}
  LINK ms_base ms_values ms_core pcre2)

# @std/time: embedded zone database (tzdata.bin, built by tools/tzdata/pack.py).
set(tzdata_c ${MS_GEN}/tzdata.c)
add_custom_command(
  OUTPUT ${tzdata_c}
  COMMAND ${CMAKE_COMMAND} -DINPUT=${CMAKE_SOURCE_DIR}/src/runtime/std/tzdata.bin -DOUTPUT=${tzdata_c} -DSYMBOL=ms_tzdata
          -P ${CMAKE_SOURCE_DIR}/cmake/EmbedBlob.cmake
  DEPENDS ${CMAKE_SOURCE_DIR}/src/runtime/std/tzdata.bin ${CMAKE_SOURCE_DIR}/cmake/EmbedBlob.cmake
  COMMENT "Embedding tzdata.bin")
ms_library(ms_std_time runtime/std
  SOURCES
    ${tzdata_c}
  LINK ms_base)

# @std/math BigInt and Decimal: arbitrary-precision integers on libcrypto's BIGNUM.
ms_library(ms_std_bignum runtime/std
  SOURCES
    bignum.c
  LINK ms_base ms_values ms_std_text openssl_crypto m)

# @std/os/system, environment, child processes, signals, and process queries.
ms_library(ms_std_process runtime/std
  SOURCES
    system.c host.c os.c process_memory.c proc.c
  LINK ms_base ms_values ms_sys ms_io ms_core ms_entry ms_std_fs uv)

# @std/fs and raw terminal natives.
ms_library(ms_std_fs runtime/std
  SOURCES
    fs.c fs_stream.c fs_watch.c terminal.c
  LINK ms_base ms_sys ms_io ms_core uv ms_std_process)

# @std/io/archive, zip, WebSocket and HTTP body compression, and the checksums: the only users of zlib.
ms_library(ms_std_zlib runtime/std
  SOURCES
    zlib.c
  LINK ms_base ms_values ms_std_text zlib)

# @std/crypto symmetric half on libcrypto: random, digests, HMAC, key derivation, AES.
ms_library(ms_std_crypto runtime/std
  SOURCES
    crypto.c crypto_pk.c
  LINK ms_base ms_values ms_std_text openssl_crypto)

# @std/net: consolidated libuv/OpenSSL/curl/HTTP-server runtime bridge.
ms_library(ms_std_net runtime/std
  SOURCES
    net_rt.c net_conn.c net_listen.c tls.c http_curl.c h2_session.c http_serve_rt.c
  LINK ms_base ms_values ms_std_text ms_sys ms_io ms_core uv ms_std_process curl nghttp2 zlib openssl_ssl openssl_crypto)
if(WIN32)
  target_link_libraries(ms_std_net PUBLIC iphlpapi) # GetNetworkParams: the host's DNS servers
endif()

# The libcrypto users compile against OpenSSL's generated headers, so they wait for its build.
foreach(target ms_std_bignum ms_std_crypto ms_std_net)
  add_dependencies(${target} openssl_build)
endforeach()

# Unit tests of pure data structures only; the corpus is the gate.
ms_executable(core_alloc_unit runtime/core SOURCES alloc_unit.c LINK ms_core)
add_test(NAME core_alloc COMMAND core_alloc_unit)
ms_executable(core_unit runtime/core SOURCES core_unit.c LINK ms_core)
add_test(NAME core_unit COMMAND core_unit)
ms_executable(shared_unit runtime/core SOURCES shared_unit.c LINK ms_core)
add_test(NAME shared_unit COMMAND shared_unit)

# ld64 resolves archive members in any order, and CMake has no RESCAN link group for it.
if(APPLE)
  set(shape_libs ms_std_text ms_std_bignum zlib ms_values ms_core ms_io ms_sys uv)
else()
  set(shape_libs "$<LINK_GROUP:RESCAN,ms_std_text,ms_std_bignum,zlib,ms_values,ms_core,ms_io,ms_sys>" uv)
endif()
ms_executable(shape_unit runtime/std SOURCES shape_unit.c LINK ${shape_libs} m)
add_test(NAME std_shape COMMAND shape_unit)

# The public suffix list is in the binary and libcurl uses it (cookies for `co.uk` are refused).
ms_executable(http_psl_unit runtime/std SOURCES http_psl_unit.c LINK curl psl_static zlib nghttp2 openssl_ssl openssl_crypto)
add_test(NAME std_psl COMMAND http_psl_unit)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR APPLE OR WIN32)
  ms_executable(malloc_unit runtime/sys SOURCES malloc_unit.c LINK ms_malloc ms_sys ms_base)
  add_test(NAME runtime_malloc COMMAND malloc_unit)
endif()

# Everything a program links, in one name.
add_library(ms_runtime INTERFACE)
target_link_libraries(ms_runtime INTERFACE ${ms_malloc_lib} ms_abi ms_sys ms_io ms_core ms_entry ms_values ms_std_text
  ms_std_time m openssl_crypto ms_std_bignum
  ms_std_net ms_std_zlib ms_std_crypto ms_std_process ms_std_fs pcre2 zlib)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND MS_LIBC STREQUAL "glibc")
  # The process entry, the stat family and aarch64 pthread_atfork that glibc 2.28 lacks; for program links, never for ms itself.
  set(glibc_compat sys/glibc_stat.c sys/glibc_start.c)
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
    list(APPEND glibc_compat sys/glibc_atfork.c)
  endif()
  ms_library(ms_glibc_compat runtime SOURCES ${glibc_compat})
  target_link_libraries(ms_runtime INTERFACE ms_glibc_compat)
endif()
