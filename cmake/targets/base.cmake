ms_library(ms_base base
  SOURCES
    duration.c alloc.c heap.c heap_large.c heap_os.c sort.c arena.c bytes.c cstr.c desc.c dir.c dylib.c env.c fatal.c file.c file_lock.c intern.c list.c map.c
    clock.c cache.c message.c ostext.c path.c path_rules.c process.c sha256.c sha256_hw.c float_parse.c decimal_parse.c float_table.c fmt.c fmt_float.c
    fmt_precision.c fmt_sink.c parallel.c search.c strbuild.c strformat.c string.c table.c utf8.c wide.c
  LINK uv)

# Unit tests of pure data structures only; the corpus is the gate.
foreach(unit safe alloc heap value map search cache sha256)
  ms_executable(${unit}_unit base SOURCES ${unit}_unit.c LINK ms_base)
  add_test(NAME base_${unit} COMMAND ${unit}_unit)
endforeach()

# The loader's unit test loads this shared library by absolute path.
add_library(dylib_probe SHARED src/base/dylib_probe.c)
ms_target_defaults(dylib_probe base)
ms_executable(dylib_unit base SOURCES dylib_unit.c LINK ms_base)
add_test(NAME base_dylib COMMAND dylib_unit $<TARGET_FILE:dylib_probe> ms_dylib_probe_add)
