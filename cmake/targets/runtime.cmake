# L1 libraries: base, abi, and the Manuscript runtime (sys, io, core, values, entry, std, glibc compat).

ms_library(ms_base base
  SOURCES
    alloc.c heap.c heap_large.c heap_os.c sort.c arena.c desc.c dylib.c file.c intern.c list.c map.c
    cache.c path.c process.c progress.c sha256.c sha256_hw.c float_parse.c fmt.c
    search.c string.c table.c utf8.c wide.c
  LINK uv)

foreach(unit safe alloc heap value map search cache sha256 progress)
  ms_executable(${unit}_unit base SOURCES ${unit}_unit.c LINK ms_base)
  add_test(NAME base_${unit} COMMAND ${unit}_unit)
endforeach()
add_library(dylib_probe SHARED src/base/dylib_probe.c)
ms_target_defaults(dylib_probe base)
ms_executable(dylib_unit base SOURCES dylib_unit.c LINK ms_base)
add_test(NAME base_dylib COMMAND dylib_unit $<TARGET_FILE:dylib_probe> ms_dylib_probe_add)

add_library(ms_abi INTERFACE)
target_link_libraries(ms_abi INTERFACE ms_base)
target_include_directories(ms_abi INTERFACE "${CMAKE_SOURCE_DIR}/src")

# One implementation per OS family; the posix files branch on __APPLE__ for macOS constants.
if(WIN32)
  set(MS_OS_DIR windows)
else()
  set(MS_OS_DIR posix)
endif()
file(GLOB ms_sys_os CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/runtime/sys/${MS_OS_DIR}/*.c")
ms_library(ms_sys runtime/sys SOURCES ${ms_sys_os} thread.c LINK ms_abi ms_base uv)
ms_executable(standard_fds_unit runtime/sys SOURCES standard_fds_unit.c LINK ms_sys)
add_test(NAME sys_standard_fds COMMAND standard_fds_unit)

ms_library(ms_io runtime/io SOURCES reactor.c io_services.c LINK ms_abi ms_base ms_sys uv)

ms_library(ms_core runtime/core
  SOURCES
    alloc.c context.c queue.c frames.c isolate.c unwind.c fault.c
    park.c task.c promise.c promise_wait.c group.c shared.c
  LINK ms_sys ms_io ms_base uv)
# Scheduler hot files compile as one unity group so task/promise/queue calls inline.
set(ms_core_hot queue.c park.c task.c promise.c promise_wait.c group.c isolate.c unwind.c)
list(TRANSFORM ms_core_hot PREPEND "${CMAKE_SOURCE_DIR}/src/runtime/core/")
set_target_properties(ms_core PROPERTIES UNITY_BUILD ON UNITY_BUILD_MODE GROUP)
set_source_files_properties(${ms_core_hot} PROPERTIES UNITY_GROUP scheduling)

ms_embed_blob(ucd_c runtime/core/ucd.bin ms_ucd)
ms_library(ms_values runtime/core SOURCES list.c map.c string.c string_text.c ${ucd_c} LINK ms_base)

# One allocator per program: symbol override on Linux/Windows, registered zone on macOS.
set(ms_malloc_lib "")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR WIN32)
  ms_library(ms_malloc runtime/sys SOURCES malloc_override.c LINK ms_base)
  set(ms_malloc_lib ms_malloc)
elseif(APPLE)
  ms_library(ms_malloc runtime/sys SOURCES malloc_zone_macos.c LINK ms_base)
  set(ms_malloc_lib ms_malloc)
endif()

ms_library(ms_entry runtime/entry SOURCES start.c LINK ms_abi ms_base ms_sys ms_io ms_core ms_malloc uv)

ms_embed_blob(html_entities_c runtime/std/html_entities.bin ms_html_entities)
ms_embed_blob(ucd_props_c runtime/std/ucd_props.bin ms_ucd_props)
ms_embed_blob(tzdata_c runtime/std/tzdata.bin ms_tzdata)

ms_library(ms_std_text runtime/std SOURCES shape.c regex.c err_text.c ${html_entities_c} ${ucd_props_c} LINK ms_base ms_values ms_core pcre2)
ms_library(ms_std_time runtime/std SOURCES ${tzdata_c} LINK ms_base)
ms_library(ms_std_bignum runtime/std SOURCES bignum.c LINK ms_base ms_values ms_std_text openssl_crypto m)
ms_library(ms_std_process runtime/std SOURCES system.c host.c os.c process_memory.c proc.c LINK ms_base ms_values ms_sys ms_io ms_core ms_entry ms_std_fs uv)
ms_library(ms_std_fs runtime/std SOURCES fs.c fs_stream.c fs_watch.c terminal.c LINK ms_base ms_sys ms_io ms_core uv ms_std_process)
ms_library(ms_std_zlib runtime/std SOURCES zlib.c LINK ms_base ms_values ms_std_text zlib)
ms_library(ms_std_sqlite runtime/std SOURCES sqlite.c sqlite_stmt.c sqlite_shape.c sqlite_vec.c sqlite_policy.c sqlite_pool.c LINK ms_base ms_values ms_sys ms_io ms_core ms_std_text ms_std_process uv sqlite3 m)
ms_library(ms_std_crypto runtime/std SOURCES crypto.c crypto_pk.c LINK ms_base ms_values ms_std_text openssl_crypto)
ms_library(ms_std_net runtime/std
  SOURCES net_rt.c net_conn.c net_listen.c tls.c http_curl.c h2_session.c http_serve_rt.c
  LINK ms_base ms_values ms_std_text ms_sys ms_io ms_core uv ms_std_process curl nghttp2 zlib openssl_ssl openssl_crypto)
if(WIN32)
  target_link_libraries(ms_std_net PUBLIC iphlpapi) # GetNetworkParams: the host's DNS servers
endif()
foreach(target ms_std_bignum ms_std_crypto ms_std_net)
  add_dependencies(${target} openssl_build)
endforeach()

# Runtime unit tests.
ms_executable(proc_unit runtime/std SOURCES proc_unit.c LINK ms_std_process ms_entry ms_std_text)
add_test(NAME std_proc COMMAND proc_unit)
ms_executable(core_alloc_unit runtime/core SOURCES alloc_unit.c LINK ms_core)
add_test(NAME core_alloc COMMAND core_alloc_unit)
ms_executable(core_unit runtime/core SOURCES core_unit.c LINK ms_values ms_core)
add_test(NAME core_unit COMMAND core_unit)
ms_executable(shared_unit runtime/core SOURCES shared_unit.c LINK ms_core)
add_test(NAME shared_unit COMMAND shared_unit)
if(APPLE)
  set(shape_libs ms_std_text ms_std_bignum zlib ms_values ms_core ms_io ms_sys uv)
else()
  set(shape_libs "$<LINK_GROUP:RESCAN,ms_std_text,ms_std_bignum,zlib,ms_values,ms_core,ms_io,ms_sys>" uv)
endif()
ms_executable(shape_unit runtime/std SOURCES shape_unit.c LINK ${shape_libs} m)
add_test(NAME std_shape COMMAND shape_unit)
ms_executable(http_psl_unit runtime/std SOURCES http_psl_unit.c LINK curl psl_static zlib nghttp2 openssl_ssl openssl_crypto)
add_test(NAME std_psl COMMAND http_psl_unit)
ms_executable(sqlite_unit runtime/std SOURCES sqlite_unit.c LINK ms_std_sqlite ms_std_process ms_std_text ms_values ms_core ms_io ms_sys uv sqlite3 m)
add_test(NAME std_sqlite COMMAND sqlite_unit)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR APPLE OR WIN32)
  ms_executable(malloc_unit runtime/sys SOURCES malloc_unit.c LINK ms_malloc ms_sys ms_base)
  add_test(NAME runtime_malloc COMMAND malloc_unit)
endif()

# Everything a Manuscript program links, in one interface target.
add_library(ms_runtime INTERFACE)
target_link_libraries(ms_runtime INTERFACE ${ms_malloc_lib} ms_abi ms_sys ms_io ms_core ms_entry ms_values ms_std_text
  ms_std_time m openssl_crypto ms_std_bignum ms_std_net ms_std_zlib ms_std_sqlite ms_std_crypto ms_std_process ms_std_fs pcre2 zlib sqlite3)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND MS_LIBC STREQUAL "glibc")
  set(glibc_compat sys/glibc_stat.c sys/glibc_start.c)
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
    list(APPEND glibc_compat sys/glibc_atfork.c)
  endif()
  ms_library(ms_glibc_compat runtime SOURCES ${glibc_compat})
  target_link_libraries(ms_runtime INTERFACE ms_glibc_compat)
endif()
