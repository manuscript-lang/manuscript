/* compiler/verify/verify.c: entry point for static verification and `ms map --view spec`. */
#include "compiler/verify/verify_internal.h"

#include "base/message.h"

void ms_verify_add(VerifyCtx *ctx, const char *code, MsName file, MsPos pos, MsSpan message, bool is_error) {
  const MsSpan file_text = ms_names_span(ctx->program->names, file);
  for (size_t i = 0; i < ctx->findings.len; i++) {
    const MsVerifyFinding *f = &ctx->findings.ptr[i];
    if (f->code == code && f->pos.line == pos.line && f->pos.column == pos.column && ms_span_equal(f->file, file_text) &&
        ms_span_equal(f->message, message)) {
      return;
    }
  }
  ms_verify_finding_list_push(&ctx->findings,
                              (MsVerifyFinding){.code = code,
                                                .file = ms_names_span(ctx->program->names, file),
                                                .pos = pos,
                                                .message = message,
                                                .is_error = is_error});
  if (is_error) {
    ctx->failed_count++;
  }
}

MsVerifyResult ms_verify_program(MsCheckProgram *program, const MsReach *reach, MsSpan z3_path, MsArena *arena) {
  VerifyCtx ctx = {.program = program, .reach = reach, .z3_path = z3_path, .arena = arena};
  ms_verify_check_rules(&ctx);
  if (ctx.has_work && ctx.failed_count == 0) {
    ms_verify_run_smt(&ctx);
  }
  MsVerifyFinding *copied = NULL;
  if (ctx.findings.len > 0) {
    copied = MS_ARENA_NEW_ARRAY(arena, MsVerifyFinding, ctx.findings.len);
    for (size_t i = 0; i < ctx.findings.len; i++) {
      copied[i] = ctx.findings.ptr[i];
    }
  }
  const MsVerifyResult result = {.findings = copied,
                                 .finding_count = (uint32_t)ctx.findings.len,
                                 .proved_count = ctx.proved_count,
                                 .failed_count = ctx.failed_count,
                                 .unverified_count = ctx.unverified_count,
                                 .solver_available = ctx.solver_available};
  ms_type_law_list_free(&ctx.laws);
  ms_verify_finding_list_free(&ctx.findings);
  ms_verify_node_list_free(&ctx.builders);
  return result;
}

static void append_line(MsStrBuild *out, const char *text) {
  ms_strbuild_append_text(out, text);
  ms_strbuild_append_byte(out, '\n');
}

void ms_verify_spec_summary(MsCheckProgram *program, const MsReach *reach, MsArena *arena, MsStrBuild *out) {
  VerifyCtx ctx = {.program = program, .reach = reach, .arena = arena};
  ms_verify_check_rules(&ctx);
  append_line(out, "SPECIFICATION SUMMARY");

  /* 1. Type laws (invariant & transition). */
  append_line(out, "\nTYPE LAWS");
  if (ctx.laws.len == 0) {
    append_line(out, "  (none)");
  }
  for (size_t i = 0; i < ctx.laws.len; i++) {
    const MsTypeLaw *law = &ctx.laws.ptr[i];
    MsStrBuild ty_name = ms_strbuild_new();
    ms_ty_show(&ty_name, program->names, &program->types, law->ty);
    const MsSpan tspan = ms_strbuild_span(&ty_name);
    if (law->invariant != NULL) {
      const MsSpan file = ms_names_span(program->names, program->modules.ptr[law->invariant->module].file);
      ms_strbuild_printf(out, "  %.*s.invariant()  (%.*s:%u)\n", (int)tspan.len, tspan.ptr, (int)file.len,
                         file.ptr, law->invariant->source->pos.line);
    }
    if (law->transition != NULL) {
      const MsSpan file = ms_names_span(program->names, program->modules.ptr[law->transition->module].file);
      ms_strbuild_printf(out, "  %.*s.transition(next)  (%.*s:%u)\n", (int)tspan.len, tspan.ptr, (int)file.len,
                         file.ptr, law->transition->source->pos.line);
    }
    ms_strbuild_free(&ty_name);
  }

  /* 2. Verify blocks. */
  append_line(out, "\nVERIFY BLOCKS");
  uint32_t verify_count = 0;
  for (uint32_t m = 0; m < program->user_modules; m++) {
    const MsModuleInfo *mod = &program->modules.ptr[m];
    const MsSpan file = ms_names_span(program->names, mod->file);
    for (uint32_t d = 0; d < mod->tree->ndecls; d++) {
      const MsDecl *decl = mod->tree->decls[d];
      if (decl->kind == MS_D_TEST && decl->u.test.verify) {
        ms_strbuild_printf(out, "  verify \"%.*s\"  (%.*s:%u)\n", (int)decl->u.test.name.len, decl->u.test.name.ptr,
                           (int)file.len, file.ptr, decl->pos.line);
        verify_count++;
      }
    }
  }
  if (verify_count == 0) {
    append_line(out, "  (none)");
  }

  /* 3. Effectful functions and permissions. */
  append_line(out, "\nEFFECTS");
  uint32_t effect_count = 0;
  for (uint32_t i = 0; i < reach->node_count; i++) {
    if (reach->node_modules[i] >= program->user_modules || reach->declared[i].count == 0) {
      continue;
    }
    const MsModuleInfo *mod = &program->modules.ptr[reach->node_modules[i]];
    const MsSpan file = ms_names_span(program->names, mod->file);
    MsSpan label = file;
    uint32_t line = 0;
    for (uint32_t d = 0; d < mod->tree->ndecls; d++) {
      const MsDecl *decl = mod->tree->decls[d];
      if (decl->kind == MS_D_FN && decl->id == reach->node_decls[i]) {
        line = decl->pos.line;
        label = ms_names_span(program->names, decl->u.fn.name);
        break;
      }
      if (decl->kind == MS_D_IMPL) {
        for (uint32_t k = 0; k < decl->u.impl.methods.len; k++) {
          const MsMethod *m = decl->u.impl.methods.ptr[k];
          if (m->id == reach->node_decls[i]) {
            line = m->pos.line;
            label = ms_names_span(program->names, m->func.name);
            break;
          }
        }
        if (line > 0) {
          break;
        }
      }
    }
    if (line > 0) {
      ms_strbuild_printf(out, "  %.*s  (%.*s:%u): ", (int)label.len, label.ptr, (int)file.len, file.ptr, line);
    } else {
      ms_strbuild_printf(out, "  %.*s: ", (int)file.len, file.ptr);
    }
    for (uint32_t e = 0; e < reach->declared[i].count; e++) {
      if (e > 0) {
        ms_strbuild_append_text(out, ", ");
      }
      ms_strbuild_append(out, reach->declared[i].names[e]);
    }
    ms_strbuild_append_byte(out, '\n');
    effect_count++;
  }
  if (effect_count == 0) {
    append_line(out, "  (all pure)");
  }

  ms_type_law_list_free(&ctx.laws);
  ms_verify_finding_list_free(&ctx.findings);
  ms_verify_node_list_free(&ctx.builders);
}
