/* compiler/verify/verify_z3.c: runs a single child Z3 process on an SMT-LIB2 script and decodes verdicts
 * and counterexample values. */
#include "compiler/verify/verify_smt.h"

#include "base/bytes.h"
#include "base/chars.h"
#include "base/file.h"
#include "base/message.h"
#include "base/path.h"
#include "base/process.h"

static MsSpan next_line(MsSpan text, size_t *cursor) {
  const size_t start = *cursor;
  if (start >= text.len) {
    return (MsSpan){0};
  }
  size_t end = start;
  while (end < text.len && text.ptr[end] != '\n') {
    end++;
  }
  *cursor = end < text.len ? end + 1 : text.len;
  size_t len = end - start;
  if (len > 0 && text.ptr[start + len - 1] == '\r') {
    len--;
  }
  return ms_span_of(text.ptr + start, len);
}

static bool parse_u32(MsSpan s, uint32_t *out) {
  s = ms_span_trim(s);
  if (s.len == 0) {
    return false;
  }
  uint32_t v = 0;
  for (size_t i = 0; i < s.len; i++) {
    if (s.ptr[i] < '0' || s.ptr[i] > '9') {
      return false;
    }
    v = v * 10 + (uint32_t)(s.ptr[i] - '0');
  }
  *out = v;
  return true;
}

/* Extracts a human-readable value from a `(get-value (sym))` response like `((sym (- 5)))` or `((sym true))`. */
static MsSpan clean_smt_value(MsArena *arena, MsSpan raw, MsSpan sym) {
  MsSpan t = ms_span_trim(raw);
  if (t.len >= 2 && t.ptr[0] == '(' && t.ptr[t.len - 1] == ')') {
    t = ms_span_trim(ms_span_of(t.ptr + 1, t.len - 2));
  }
  if (t.len >= 2 && t.ptr[0] == '(' && t.ptr[t.len - 1] == ')') {
    t = ms_span_trim(ms_span_of(t.ptr + 1, t.len - 2));
  }
  if (ms_span_starts_with(t, sym) && t.len > sym.len) {
    t = ms_span_trim(ms_span_of(t.ptr + sym.len, t.len - sym.len));
  }
  /* Rewrite `(- N)` into `-N`. */
  if (t.len >= 4 && t.ptr[0] == '(' && t.ptr[1] == '-' && t.ptr[2] == ' ' && t.ptr[t.len - 1] == ')') {
    const MsSpan num = ms_span_trim(ms_span_of(t.ptr + 3, t.len - 4));
    return ms_message_format(arena, "-%S", num);
  }
  return ms_arena_copy(arena, t);
}

static MsSpan format_enum_or_val(const VerifyCtx *ctx, MsTy ty, MsSpan val) {
  if (ty != MS_TY_NONE) {
    const MsTyRow *row = ms_ty_row(&ctx->program->types, ty);
    if (row->kind == MS_TY_ALTERNATIVE && row->def != 0) {
      uint32_t idx = 0;
      if (parse_u32(val, &idx)) {
        const MsDef *def = ms_defs_get(&ctx->program->defs, row->def);
        if (idx < def->cases.len) {
          return ms_message_format(ctx->arena, "%S.%S", ms_names_span(ctx->program->names, row->name),
                                   ms_names_span(ctx->program->names, def->cases.ptr[idx].name));
        }
      }
    }
  }
  return val;
}

static void report_vc(VerifyCtx *ctx, const MsVerifyVc *vc, MsSpan verdict, const MsSpan *values, uint32_t value_count) {
  if (vc->expect_sat) {
    /* Vacuity check: must be sat (satisfiable). */
    if (ms_span_is_text(verdict, "unsat")) {
      ms_verify_add(ctx, "MSV007", vc->file, vc->pos,
                    ms_message_format(ctx->arena,
                                      "%S is vacuously unsatisfiable (contradictory assumptions); relax `require` or `invariant`",
                                      vc->label),
                    true);
    }
    return;
  }
  if (ms_span_is_text(verdict, "unsat")) {
    ctx->proved_count++;
    return;
  }
  if (ms_span_is_text(verdict, "sat")) {
    MsStrBuild msg = ms_strbuild_new();
    ms_strbuild_append(&msg, vc->label);
    ms_strbuild_append_text(&msg, " can fail");
    if (value_count > 0) {
      ms_strbuild_append_text(&msg, " (counterexample: ");
      uint32_t shown = 0;
      for (uint32_t i = 0; i < value_count && i < vc->model_count; i++) {
        if (shown > 0) {
          ms_strbuild_append_text(&msg, ", ");
        }
        ms_strbuild_append(&msg, vc->models[i].label);
        ms_strbuild_append_text(&msg, " = ");
        ms_strbuild_append(&msg, format_enum_or_val(ctx, vc->models[i].ty, values[i]));
        shown++;
      }
      ms_strbuild_append_byte(&msg, ')');
    }
    ms_strbuild_append_text(&msg, "; strengthen guards or fix the logic");
    ms_verify_add(ctx, "MSV008", vc->file, vc->pos, ms_arena_copy(ctx->arena, ms_strbuild_span(&msg)), true);
    ms_strbuild_free(&msg);
    return;
  }
  ctx->unverified_count++;
  ms_verify_add(ctx, "MSV009", vc->file, vc->pos,
                ms_message_format(ctx->arena,
                                  "%S could not be verified (solver returned `%S`); simplify the property or split into smaller lemmas",
                                  vc->label, verdict),
                true);
}

static bool has_path_sep(MsSpan path) {
  for (size_t i = 0; i < path.len; i++) {
    if (path.ptr[i] == '/' || path.ptr[i] == '\\') {
      return true;
    }
  }
  return false;
}

void ms_verify_execute_z3(VerifyCtx *ctx, MsSpan script, const MsVerifyVc *vcs, uint32_t vc_count) {
  if (vc_count == 0) {
    return;
  }
  const MsSpan z3 = ctx->z3_path.len > 0 ? ctx->z3_path : ms_span_of_text("z3");
  const bool found = has_path_sep(z3) ? ms_file_is_regular(z3) : ms_process_find(z3);
  if (!found) {
    ctx->solver_available = false;
    ctx->unverified_count += vc_count;
    ms_verify_add(ctx, "MSV009", vcs[0].file, vcs[0].pos,
                  ms_message_format(ctx->arena,
                                    "static verification requires `z3`, but `%S` was not found; reinstall ms or set MS_Z3",
                                    z3),
                  true);
    return;
  }
  ctx->solver_available = true;
  MsString tmp_root = ms_temp_dir();
  MsString dir = {0};
  if (!ms_dir_make_temp(ms_string_span(&tmp_root), ms_span_of_text("ms-verify-"), &dir)) {
    ms_string_release(&tmp_root);
    ctx->unverified_count += vc_count;
    ms_verify_add(ctx, "MSV009", vcs[0].file, vcs[0].pos,
                  ms_span_of_text("static verification could not create a temporary directory for z3"), true);
    return;
  }
  ms_string_release(&tmp_root);

  MsStrBuild smt_path = ms_strbuild_new();
  ms_path_append_joined(&smt_path, ms_string_span(&dir), ms_span_of_text("query.smt2"));
  MsStrBuild out_path = ms_strbuild_new();
  ms_path_append_joined(&out_path, ms_string_span(&dir), ms_span_of_text("out.txt"));

  const bool wrote = ms_file_write(ms_strbuild_span(&smt_path), script);
  if (wrote) {
    const MsSpan argv[3] = {z3, ms_span_of_text("-smt2"), ms_strbuild_span(&smt_path)};
    const MsProcessSpec spec = {.argv = argv, .argc = 3, .log_path = ms_strbuild_span(&out_path)};
    int exit_status = 0;
    MsStrBuild err = ms_strbuild_new();
    const bool ran = ms_process_run(&spec, &exit_status, &err);
    ms_strbuild_free(&err);
    if (ran) {
      MsBytes out_bytes = {0};
      uint32_t answered = 0;
      bool solver_error = (exit_status != 0);
      if (ms_file_read(ms_strbuild_span(&out_path), &out_bytes)) {
        const MsSpan text = ms_span_of(out_bytes.ptr, out_bytes.len);
        size_t cursor = 0;
        while (cursor < text.len) {
          MsSpan line = ms_span_trim(next_line(text, &cursor));
          if (ms_span_starts_with_text(line, "(error ")) {
            solver_error = true;
            continue;
          }
          if (!ms_span_starts_with_text(line, "VC ")) {
            continue;
          }
          uint32_t id = 0;
          if (!parse_u32(ms_span_of(line.ptr + 3, line.len - 3), &id) || id >= vc_count) {
            continue;
          }
          const MsVerifyVc *vc = &vcs[id];
          MsSpan verdict = ms_span_trim(next_line(text, &cursor));
          MsSpan *vals = NULL;
          uint32_t nvals = 0;
          if (!vc->expect_sat && ms_span_is_text(verdict, "sat") && vc->model_count > 0) {
            vals = MS_ARENA_NEW_ARRAY(ctx->arena, MsSpan, vc->model_count);
            for (uint32_t k = 0; k < vc->model_count && cursor < text.len; k++) {
              const MsSpan raw = next_line(text, &cursor);
              vals[nvals++] = clean_smt_value(ctx->arena, raw, vc->models[k].smt_sym);
            }
          }
          report_vc(ctx, vc, verdict, vals, nvals);
          answered++;
        }
        ms_bytes_free(&out_bytes);
      }
      if (answered < vc_count || (solver_error && answered == 0)) {
        ctx->unverified_count += (answered < vc_count ? vc_count - answered : vc_count);
        ms_verify_add(ctx, "MSV009", vcs[0].file, vcs[0].pos,
                      ms_span_of_text("z3 exited without answering all verification conditions"), true);
      }
    } else {
      ctx->unverified_count += vc_count;
      ms_verify_add(ctx, "MSV009", vcs[0].file, vcs[0].pos,
                    ms_message_format(ctx->arena, "failed to launch `%S` for static verification", z3), true);
    }
  }

  ms_strbuild_free(&smt_path);
  ms_strbuild_free(&out_path);
  ms_path_remove_tree(ms_string_span(&dir));
  ms_string_release(&dir);
}
