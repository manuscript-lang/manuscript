ms_library(ms_tooling tooling
  SOURCES
    lint_rules.c lint.c lint_metrics.c lint_defaults.c lint_returns.c lint_bytes.c lint_sentinels.c lint_settings.c lint_text.c lint_effects.c lint_imports.c lint_unreachable.c lint_matches.c lint_syntax.c lint_calls.c
    lint_banned.c lint_idioms.c lint_promises.c lint_recursion.c lint_terse.c lint_terse_stmts.c inspect.c
    doc_comment.c decl_header.c guide.c guide_pages.c search_text.c
    occurrence.c json_value.c findings.c snippet.c checked_input.c
    format.c format_layout.c format_passes.c partial.c effects_reach.c diag_json.c
  LINK ms_base ms_syntax ms_project ms_check ms_modcache ms_own)
target_compile_definitions(ms_tooling PRIVATE MS_VERSION="${MS_VERSION_TEXT}")
ms_executable(findings_unit tooling SOURCES findings_unit.c LINK ms_tooling)
add_test(NAME findings_unit COMMAND findings_unit)
