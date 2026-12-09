ms_executable(ms_lint lint SOURCES main.c rules.c layers.c repo.c text.c natives.c)

# `cmake --build <dir> --target lint`: lists the repository's files, then runs ms_lint.
add_custom_target(lint
  COMMAND ${CMAKE_COMMAND}
    "-DMS_LINT=$<TARGET_FILE:ms_lint>"
    "-DSOURCE_DIR=${CMAKE_SOURCE_DIR}"
    "-DLIST_FILE=${CMAKE_BINARY_DIR}/lint-files.txt"
    -P "${CMAKE_SOURCE_DIR}/cmake/RunLint.cmake"
  DEPENDS ms_lint
  USES_TERMINAL
  COMMENT "Running ms_lint")

# `--target format-check` fails when the C of MS_FORMAT_DIRS differs from src/.clang-format; `--target format`
# rewrites it. The compiler, tooling, cli, lsp and lint directories join the list once their reformat lands.
set(MS_FORMAT_DIRS runtime,base,abi)
find_program(MS_CLANG_FORMAT NAMES clang-format-18 clang-format)
foreach(fix OFF ON)
  set(target format-check)
  if(fix)
    set(target format)
  endif()
  add_custom_target(${target}
    COMMAND ${CMAKE_COMMAND} "-DCLANG_FORMAT=${MS_CLANG_FORMAT}" "-DSOURCE_DIR=${CMAKE_SOURCE_DIR}"
      "-DDIRS=${MS_FORMAT_DIRS}" "-DFIX=${fix}" -P "${CMAKE_SOURCE_DIR}/cmake/FormatCheck.cmake"
    USES_TERMINAL
    COMMENT "Formatting C (FIX=${fix})")
endforeach()
