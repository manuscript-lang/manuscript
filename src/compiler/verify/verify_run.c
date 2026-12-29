/* compiler/verify/verify_run.c: top-level MIR-to-Lean driver and optional `lake env lean` runner
 * that checks generated Lean 4 proofs and maps errors back to Manuscript source locations. */
#include "compiler/verify/verify_internal.h"

#include "base/env.h"
#include "base/file.h"
#include "base/list.h"
#include "base/message.h"
#include "base/path.h"
#include "base/process.h"

#include <stdlib.h>

MS_LIST_DEFINE(RunFindingList, run_finding_list, MsVerifyFinding)

typedef struct VerifySite {
  uint32_t lean_line;
  MsSpan file;
  uint32_t ms_line;
  MsSpan label;
} VerifySite;

MS_LIST_DEFINE(VerifySiteList, verify_site_list, VerifySite)

static bool find_lake_executable(MsStrBuild *out) {
  MsString env = ms_string_empty();
  if (ms_env_get("MS_LAKE", &env)) {
    const MsSpan sp = ms_string_span(&env);
    if (sp.len > 0 && ms_file_is_regular(sp)) {
      ms_strbuild_append(out, sp);
      ms_string_release(&env);
      return true;
    }
    ms_string_release(&env);
  }
  if (ms_process_find(ms_span_of_text("lake"))) {
    ms_strbuild_append_text(out, "lake");
    return true;
  }
  MsString home = ms_string_empty();
#ifdef _WIN32
  const bool have_home = ms_env_get("USERPROFILE", &home) || ms_env_get("HOME", &home);
  static const char ELAN_REL[] = "/.elan/bin/lake.exe";
#else
  const bool have_home = ms_env_get("HOME", &home);
  static const char ELAN_REL[] = "/.elan/bin/lake";
#endif
  if (have_home) {
    MsStrBuild cand = ms_strbuild_new();
    ms_strbuild_append(&cand, ms_string_span(&home));
    ms_strbuild_append_text(&cand, ELAN_REL);
    ms_string_release(&home);
    if (ms_file_is_regular(ms_strbuild_span(&cand))) {
      ms_strbuild_append(out, ms_strbuild_span(&cand));
      ms_strbuild_free(&cand);
      return true;
    }
    ms_strbuild_free(&cand);
  }
  return false;
}

static bool has_lean_package(MsSpan dir) {
  MsStrBuild check = ms_strbuild_new();
  ms_strbuild_append(&check, dir);
  ms_strbuild_append_text(&check, "/lakefile.toml");
  const bool ok = ms_file_is_regular(ms_strbuild_span(&check));
  ms_strbuild_free(&check);
  return ok;
}

static bool search_up_for_lean_dir(MsSpan start, MsStrBuild *out) {
  MsStrBuild cur = ms_strbuild_new();
  ms_strbuild_append(&cur, start);
  for (;;) {
    MsStrBuild cand = ms_strbuild_new();
    ms_strbuild_append(&cand, ms_strbuild_span(&cur));
    ms_strbuild_append_text(&cand, "/lean");
    if (has_lean_package(ms_strbuild_span(&cand))) {
      ms_strbuild_append(out, ms_strbuild_span(&cand));
      ms_strbuild_free(&cand);
      ms_strbuild_free(&cur);
      return true;
    }
    ms_strbuild_free(&cand);
    const MsSpan parent = ms_path_parent(ms_strbuild_span(&cur));
    if (parent.len == 0 || parent.len >= cur.bytes.len) break;
    cur.bytes.len = parent.len;
  }
  ms_strbuild_free(&cur);
  return false;
}

static bool find_lean_package_dir(MsStrBuild *out) {
  MsString env = ms_string_empty();
  if (ms_env_get("MS_LEAN_DIR", &env)) {
    const MsSpan sp = ms_string_span(&env);
    if (sp.len > 0 && has_lean_package(sp)) {
      ms_strbuild_append(out, sp);
      ms_string_release(&env);
      return true;
    }
    ms_string_release(&env);
  }
  MsString cwd = ms_string_empty();
  if (ms_dir_current(&cwd)) {
    const bool found = search_up_for_lean_dir(ms_string_span(&cwd), out);
    ms_string_release(&cwd);
    if (found) return true;
  }
  MsString exe = ms_string_empty();
  if (ms_process_executable(&exe)) {
    const bool found = search_up_for_lean_dir(ms_path_parent(ms_string_span(&exe)), out);
    ms_string_release(&exe);
    if (found) return true;
  }
  return false;
}

static bool is_site_kind_prefix(MsSpan s) {
  static const char *const KINDS[] = {"verify ", "invariant ", "transition ", "constructor ", "fault_free ", "precond_safe "};
  for (size_t i = 0; i < MS_COUNT_OF(KINDS); i++) {
    if (ms_span_starts_with(s, ms_span_of_text(KINDS[i]))) return true;
  }
  return false;
}

static void parse_marker_site(MsSpan rest, uint32_t line_no, MsArena *arena, VerifySiteList *out) {
  size_t sp = rest.len;
  for (size_t i = 0; i < rest.len; i++) {
    if (rest.ptr[i] == ' ' && i + 1 < rest.len &&
        is_site_kind_prefix(ms_span_of(rest.ptr + i + 1, rest.len - i - 1))) {
      sp = i;
      break;
    }
  }
  if (sp == rest.len) {
    sp = 0;
    while (sp < rest.len && rest.ptr[sp] != ' ') sp++;
  }
  const MsSpan loc = ms_span_of(rest.ptr, sp);
  size_t colon = loc.len;
  while (colon > 0 && loc.ptr[colon - 1] != ':') colon--;
  MsSpan file = loc;
  uint32_t ms_line = 1;
  if (colon > 0) {
    file = ms_span_of(loc.ptr, colon - 1);
    uint32_t v = 0;
    for (size_t k = colon; k < loc.len && loc.ptr[k] >= '0' && loc.ptr[k] <= '9'; k++) {
      v = v * 10 + (uint32_t)(loc.ptr[k] - '0');
    }
    if (v > 0) ms_line = v;
  }
  const MsSpan label = sp + 1 < rest.len ? ms_span_of(rest.ptr + sp + 1, rest.len - sp - 1) : (MsSpan){0};
  verify_site_list_push(out, (VerifySite){
                                 .lean_line = line_no,
                                 .file = ms_arena_copy(arena, file),
                                 .ms_line = ms_line,
                                 .label = ms_arena_copy(arena, label),
                             });
}

/* Parses `-- @ms-verify-site` and `-- @ms-verify-unverified` markers from generated Lean source. */
static void collect_verify_sites(MsSpan lean_src, MsArena *arena, VerifySiteList *sites,
                                 VerifySiteList *unverified) {
  static const char SITE_PREFIX[] = "-- @ms-verify-site ";
  static const char UNVERIFIED_PREFIX[] = "-- @ms-verify-unverified ";
  const size_t slen = sizeof(SITE_PREFIX) - 1;
  const size_t ulen = sizeof(UNVERIFIED_PREFIX) - 1;
  uint32_t line_no = 1;
  size_t at = 0;
  while (at < lean_src.len) {
    size_t end = at;
    while (end < lean_src.len && lean_src.ptr[end] != '\n') end++;
    const MsSpan line = ms_span_of(lean_src.ptr + at, end - at);
    if (line.len > slen && ms_span_starts_with(line, ms_span_of_text(SITE_PREFIX))) {
      parse_marker_site(ms_span_of(line.ptr + slen, line.len - slen), line_no, arena, sites);
    } else if (unverified != NULL && line.len > ulen &&
               ms_span_starts_with(line, ms_span_of_text(UNVERIFIED_PREFIX))) {
      parse_marker_site(ms_span_of(line.ptr + ulen, line.len - ulen), line_no, arena, unverified);
    }
    at = end < lean_src.len ? end + 1 : end;
    line_no++;
  }
}

static const VerifySite *site_for_lean_line(const VerifySiteList *sites, uint32_t lean_line) {
  const VerifySite *best = NULL;
  for (size_t i = 0; i < sites->len; i++) {
    if (sites->ptr[i].lean_line <= lean_line) best = &sites->ptr[i];
    else break;
  }
  return best;
}

static bool parse_lean_error_line(MsSpan line, uint32_t *line_out, MsSpan *msg_out) {
  size_t err_pos = 0;
  if (!ms_span_find(line, ms_span_of_text(": error"), &err_pos)) return false;
  /* Formats: `<path>:<line>:<col>: error: <msg>` or `<path>:<line>:<col>: error(lean.code): <msg>` */
  size_t mstart = 0;
  if (err_pos + 7 < line.len && line.ptr[err_pos + 7] == ':') {
    mstart = err_pos + 8;
  } else if (err_pos + 7 < line.len && line.ptr[err_pos + 7] == '(') {
    size_t close = err_pos + 8;
    while (close + 1 < line.len && !(line.ptr[close] == ')' && line.ptr[close + 1] == ':')) close++;
    if (close + 1 >= line.len) return false;
    mstart = close + 2;
  } else {
    return false;
  }
  size_t c2 = err_pos;
  while (c2 > 0 && line.ptr[c2 - 1] != ':') c2--;
  if (c2 == 0 || c2 == err_pos) return false;
  for (size_t k = c2; k < err_pos; k++) {
    if (line.ptr[k] < '0' || line.ptr[k] > '9') return false;
  }
  size_t c1 = c2 - 1;
  while (c1 > 0 && line.ptr[c1 - 1] != ':') c1--;
  if (c1 + 1 >= c2) return false;
  uint32_t ln = 0;
  for (size_t k = c1; k + 1 < c2; k++) {
    if (line.ptr[k] < '0' || line.ptr[k] > '9') return false;
    ln = ln * 10 + (uint32_t)(line.ptr[k] - '0');
  }
  if (ln == 0) return false;
  *line_out = ln;
  MsSpan msg = mstart < line.len ? ms_span_of(line.ptr + mstart, line.len - mstart) : ms_span_of_text("proof failed");
  while (msg.len > 0 && (msg.ptr[0] == ' ' || msg.ptr[0] == '\t')) { msg.ptr++; msg.len--; }
  while (msg.len > 0 && (msg.ptr[msg.len - 1] == ' ' || msg.ptr[msg.len - 1] == '\r')) msg.len--;
  *msg_out = msg;
  return true;
}

static bool lower_and_emit(MsCheckProgram *program, uint32_t entry_module, MsSpan only_filter,
                           MsArena *arena, MsVerifyLeanMeta *meta_out, MsStrBuild *lean_out, MsStrBuild *why) {
  MirModule module;
  mir_module_init(&module);
  MsVerifyLowered lowered = {0};
  MirPipelineOptions p = {.verify = true, .checks = true};
  bool ok = ms_lower_verify(program, entry_module, &module, &lowered, why) &&
            mir_pipeline_prepare(&module, &p, why) &&
            mir_optimize_local(&module, true, why);
  if (ok) {
    ms_verify_emit_lean_ir(&module, &lowered, only_filter, arena, meta_out, lean_out);
    ms_verify_emit_lean_proofs(meta_out, lean_out);
    /* Count Proven / Assumed / Unverified across non-glue functions matching filter. */
    uint32_t proven = 0, assumed = 0, unverified = 0;
    for (size_t fi = 0; fi < module.funcs.len; fi++) {
      const MirFunc *fn = &module.funcs.ptr[fi];
      if (fn->glue) continue;
      if (only_filter.len > 0) {
        size_t at = 0;
        if (fn->loc.file >= module.files.len || !ms_span_find(module.files.ptr[fn->loc.file], only_filter, &at)) continue;
      }
      const MsVerifyFuncInfo *info = &meta_out->finfo[fi];
      if (!info->trans_has_fault_sites && info->trust == MS_VT_PROVEN && !info->trans_has_loops && !info->trans_has_indirect) proven++;
      else if (!info->trans_has_fault_sites && !info->trans_has_indirect &&
               ((info->trust == MS_VT_ASSUMED && !info->trans_has_loops) ||
                (info->counted_loop && !info->trans_has_uncounted_loop && info->trust != MS_VT_UNVERIFIED))) assumed++;
      else unverified++;
    }
    meta_out->proven_count = proven;
    meta_out->assumed_count = assumed;
    meta_out->unverified_count = unverified;
  }
  mir_module_free(&module);
  return ok;
}

bool ms_verify_emit_lean(MsCheckProgram *program, uint32_t entry_module, MsSpan only_filter,
                         MsStrBuild *out, MsStrBuild *why) {
  MsArena scratch = ms_arena_new();
  MsVerifyLeanMeta meta = {0};
  const bool ok = lower_and_emit(program, entry_module, only_filter, &scratch, &meta, out, why);
  ms_arena_free(&scratch);
  return ok;
}

bool ms_verify_run_lean(MsCheckProgram *program, uint32_t entry_module, MsSpan only_filter,
                        MsArena *arena, MsVerifyResult *out, MsStrBuild *report, MsStrBuild *why) {
  *out = (MsVerifyResult){0};
  if (!ms_verify_check_rules(program, arena, out)) {
    return false;
  }

  MsStrBuild lean_src = ms_strbuild_new();
  MsVerifyLeanMeta meta = {0};
  if (!lower_and_emit(program, entry_module, only_filter, arena, &meta, &lean_src, why)) {
    ms_strbuild_free(&lean_src);
    return false;
  }

  out->proven_count = meta.proven_count;
  out->assumed_count = meta.assumed_count;
  out->unverified_count = meta.unverified_count;

  VerifySiteList sites = {0};
  VerifySiteList unverified = {0};
  collect_verify_sites(ms_strbuild_span(&lean_src), arena, &sites, &unverified);

  MsStrBuild lake = ms_strbuild_new(), lean_dir = ms_strbuild_new();
  const bool have_lean = find_lake_executable(&lake) && find_lean_package_dir(&lean_dir);
  out->lean_available = have_lean;

  RunFindingList findings = {0};
  bool lean_ok = unverified.len == 0;
  for (size_t ui = 0; ui < unverified.len; ui++) {
    const VerifySite *u = &unverified.ptr[ui];
    MsStrBuild msg = ms_strbuild_new();
    if (u->label.len > 0) {
      ms_strbuild_printf(&msg, "could not lift verification obligation for %.*s to Lean 4",
                         (int)u->label.len, u->label.ptr);
    } else {
      ms_strbuild_append_text(&msg, "could not lift verification obligation to Lean 4");
    }
    run_finding_list_push(&findings, (MsVerifyFinding){
                                         .code = "MSV008",
                                         .file = u->file,
                                         .pos = {.line = u->ms_line, .column = 1},
                                         .message = ms_arena_copy(arena, ms_strbuild_span(&msg)),
                                         .is_error = true,
                                     });
    ms_strbuild_free(&msg);
  }

  if (have_lean) {
    MsString tmp_parent = ms_temp_dir();
    MsString tmp_dir = ms_string_empty();
    if (ms_dir_make_temp(ms_string_span(&tmp_parent), ms_span_of_text("ms-lean-"), &tmp_dir)) {
      MsStrBuild src_path = ms_strbuild_new(), log_path = ms_strbuild_new();
      ms_strbuild_append(&src_path, ms_string_span(&tmp_dir));
      ms_strbuild_append_text(&src_path, "/Verify.lean");
      ms_strbuild_append(&log_path, ms_string_span(&tmp_dir));
      ms_strbuild_append_text(&log_path, "/lean.log");
      if (ms_file_write(ms_strbuild_span(&src_path), ms_strbuild_span(&lean_src))) {
        const MsSpan argv[4] = {
            ms_strbuild_span(&lake),
            ms_span_of_text("env"),
            ms_span_of_text("lean"),
            ms_strbuild_span(&src_path),
        };
        const MsProcessSpec spec = {
            .argv = argv,
            .argc = 4,
            .directory = ms_strbuild_span(&lean_dir),
            .log_path = ms_strbuild_span(&log_path),
        };
        int status = 0;
        MsStrBuild proc_err = ms_strbuild_new();
        if (!ms_process_run(&spec, &status, &proc_err)) {
          lean_ok = false;
          run_finding_list_push(&findings, (MsVerifyFinding){
                                               .code = "MSV009",
                                               .message = ms_arena_copy(arena, ms_strbuild_span(&proc_err)),
                                               .is_error = true,
                                           });
        } else if (status != 0) {
          lean_ok = false;
          MsBytes log = {0};
          const size_t before_lean = findings.len;
          if (ms_file_read(ms_strbuild_span(&log_path), &log)) {
            const MsSpan text = ms_span_of(log.ptr, log.len);
            size_t at = 0;
            while (at < text.len) {
              size_t end = at;
              while (end < text.len && text.ptr[end] != '\n') end++;
              const MsSpan line = ms_span_of(text.ptr + at, end - at);
              uint32_t lnum = 0;
              MsSpan emsg = {0};
              if (parse_lean_error_line(line, &lnum, &emsg)) {
                const VerifySite *site = site_for_lean_line(&sites, lnum);
                MsStrBuild full = ms_strbuild_new();
                if (site != NULL && site->label.len > 0) {
                  ms_strbuild_printf(&full, "Lean 4 verification failed for %.*s: %.*s",
                                     (int)site->label.len, site->label.ptr, (int)emsg.len, emsg.ptr);
                } else {
                  ms_strbuild_printf(&full, "Lean 4 verification failed: %.*s", (int)emsg.len, emsg.ptr);
                }
                run_finding_list_push(&findings, (MsVerifyFinding){
                                                     .code = "MSV008",
                                                     .file = site != NULL ? site->file : (MsSpan){0},
                                                     .pos = {.line = site != NULL ? site->ms_line : 1, .column = 1},
                                                     .message = ms_arena_copy(arena, ms_strbuild_span(&full)),
                                                     .is_error = true,
                                                 });
                ms_strbuild_free(&full);
              }
              at = end < text.len ? end + 1 : end;
            }
            ms_bytes_free(&log);
          }
          if (findings.len == before_lean) {
            run_finding_list_push(&findings, (MsVerifyFinding){
                                                 .code = "MSV008",
                                                 .message = ms_span_of_text("Lean 4 verification failed"),
                                                 .is_error = true,
                                             });
          }
        }
        ms_strbuild_free(&proc_err);
      } else {
        lean_ok = false;
        run_finding_list_push(&findings, (MsVerifyFinding){
                                             .code = "MSV009",
                                             .message = ms_span_of_text("failed to write temporary Lean verification file"),
                                             .is_error = true,
                                         });
      }
      ms_strbuild_free(&src_path);
      ms_strbuild_free(&log_path);
      ms_path_remove_tree(ms_string_span(&tmp_dir));
      ms_string_release(&tmp_dir);
    } else {
      lean_ok = false;
      run_finding_list_push(&findings, (MsVerifyFinding){
                                           .code = "MSV009",
                                           .message = ms_span_of_text("failed to create temporary directory for Lean verification"),
                                           .is_error = true,
                                       });
    }
    ms_string_release(&tmp_parent);
  }

  if (findings.len > 0) {
    MsVerifyFinding *arr = MS_ARENA_NEW_ARRAY(arena, MsVerifyFinding, findings.len);
    __builtin_memcpy(arr, findings.ptr, findings.len * sizeof(MsVerifyFinding));
    out->findings = arr;
    out->finding_count = (uint32_t)findings.len;
    out->failed_count = (uint32_t)findings.len;
  }

  if (report != NULL) {
    if (have_lean) {
      ms_strbuild_printf(report, "lean: %s (%zu obligations checked; functions: %u proven, %u assumed, %u unverified)\n",
                         lean_ok ? "ok" : "failed", sites.len, out->proven_count, out->assumed_count, out->unverified_count);
    } else {
      ms_strbuild_printf(report, "lean: toolchain not found (install Lean 4 / lake to run proofs; functions: %u proven, %u assumed, %u unverified)\n",
                         out->proven_count, out->assumed_count, out->unverified_count);
    }
  }

  verify_site_list_free(&unverified);
  verify_site_list_free(&sites);
  run_finding_list_free(&findings);
  ms_strbuild_free(&lake);
  ms_strbuild_free(&lean_dir);
  ms_strbuild_free(&lean_src);
  return lean_ok && out->finding_count == 0;
}
