/* The optimisation pipeline: which passes run, and in what order. Every build type runs it. Each function's
 * rounds read the module as it was before the round and only the results are stored afterwards, so a function
 * never sees another's half-optimised body, which keeps the output independent of the order functions are
 * visited. */
#include <stdio.h>

#include "base/env.h"
#include "base/fatal.h"
#include "compiler/mir/mir_pass.h"
#include "compiler/mir/mir_verify.h"
#include "compiler/opt/opt_inline.h"
#include "compiler/opt/opt_pass.h"
#include "compiler/opt/opt_util.h"

/* Rounds of the per-function passes. */
#define OPT_FUNCTION_ROUNDS 3
/* Functions a worker takes at a time: most are small, and a batch keeps the claims few. */
#define OPT_FUNCTIONS_PER_BATCH 16

/* The per-function passes, in the order a round runs them. A pass runs again in a later round only when a pass that
 * can give it new work changed the function since it last ran. `simplify` is the cleanup that consumes every other
 * pass's output. `range` and `twins` found nothing on a second run in any of 480 programs (the benchmark suite, the
 * yaml library, fixtures): the second and third `range` runs were a quarter of the per-function time. The rest go
 * again after `simplify` changed the function. */
typedef enum FuncPass { FP_OPTPARAM, FP_SIMPLIFY, FP_COPYELIM, FP_RANGE, FP_IFCONV, FP_TWINS, FP_COUNT } FuncPass;

#define FP_BIT(p) (1u << (p))
#define FP_ALL (FP_BIT(FP_COUNT) - 1u)

static const uint32_t func_pass_enabled_by[FP_COUNT] = {
    [FP_OPTPARAM] = FP_BIT(FP_SIMPLIFY),
    [FP_SIMPLIFY] = FP_ALL & ~FP_BIT(FP_SIMPLIFY),
    [FP_COPYELIM] = FP_BIT(FP_SIMPLIFY),
    [FP_RANGE] = 0,
    [FP_IFCONV] = FP_BIT(FP_SIMPLIFY) | FP_BIT(FP_RANGE),
    [FP_TWINS] = 0,
};

static bool run_func_pass(MirModule *m, MirFunc *f, FuncPass pass) {
  static const char *const names[FP_COUNT] = {"optparam", "simplify", "copyelim", "range", "ifconv", "twins"};
  if (opt_pass_off(names[pass])) {
    return false;
  }
  switch (pass) {
  case FP_OPTPARAM: return opt_optparam_func(m, f);
  case FP_SIMPLIFY: return opt_simplify_func(m, f);
  case FP_COPYELIM: return opt_copyelim_func(m, f);
  case FP_RANGE: return opt_range_func(m, f);
  case FP_IFCONV: return opt_ifconv_func(m, f);
  case FP_TWINS: return opt_twins_func(m, f);
  case FP_COUNT: break;
  }
  return false;
}

/* One round: every pass that has work. `dirty[p]` holds the passes that changed the function since `p` last ran;
 * the first round runs everything. */
static bool function_round(MirModule *m, MirFunc *f, uint32_t *dirty, bool first) {
  bool changed = false;
  for (uint32_t p = 0; p < FP_COUNT; p++) {
    if (!first && (dirty[p] & func_pass_enabled_by[p]) == 0) {
      continue;
    }
    dirty[p] = 0;
    if (run_func_pass(m, f, (FuncPass)p)) {
      changed = true;
      for (uint32_t q = 0; q < FP_COUNT; q++) {
        dirty[q] |= q == p ? 0 : FP_BIT(p);
      }
    }
  }
  return changed;
}

static bool function_step(MirModule *view, MirFunc *f, void *context) {
  (void)context;
  bool changed = false;
  uint32_t dirty[FP_COUNT] = {0};
  for (int round = 0; round < OPT_FUNCTION_ROUNDS; round++) {
    if (!function_round(view, f, dirty, round == 0)) {
      break;
    }
    changed = true;
  }
  return changed;
}

/* Runs each function's rounds (at most three, stopping at the first that changes nothing) in parallel. */
static void function_passes(MirModule *m) {
  (void)opt_for_each_func(m, function_step, NULL);
}

typedef bool (*OptRun)(MirModule *m);
typedef struct OptStep {
  const char *name;
  OptRun run;
} OptStep;
#define STEP(fn) {#fn, fn}

/* The in-place append becomes an inlinable fast path, so inline its `inline(always)` helper. */
static bool strfuse_step(MirModule *m) {
  bool changed = !opt_pass_off("strfuse") && opt_strfuse(m);
  if (!opt_pass_off("appendfast") && opt_appendfast(m)) {
    changed |= opt_inline_always(m);
  }
  return changed;
}

/* The runtime fast paths are `inline(always)` helpers, so inline only those helpers. */
static bool fastpaths_step(MirModule *m) {
  bool changed = !opt_pass_off("viewfast") && opt_viewfast(m);
  changed |= !opt_pass_off("bytesfast") && opt_bytesfast(m);
  changed |= !opt_pass_off("strfast") && opt_strfast(m);
  return changed && opt_inline_always(m);
}

/* A loop body that can fault carries an unwinding test after each call; fusion needs the plain block shapes, so the
 * tests that cannot fire go first. Fused loops leave dead values and merge blocks, so the simplifier cleans up after them. */
static bool opt_fuse_step(MirModule *m) {
  bool changed = false;
  (void)opt_unwind_sites(m);
  (void)opt_unwind_thread(m);
  (void)opt_simplify(m);
  while (opt_fuse(m)) {
    changed = true;
    (void)opt_simplify(m);
  }
  return changed;
}

/* Probe expansion introduces inline-always lookup helpers; run the inliner first so small wrappers like
 * Map.get_or / Set.contains inline into callers before their bodies grow. */
static bool probe_step(MirModule *m) {
  return opt_probe(m) && opt_inline_always(m);
}

static const OptStep early_steps[] = {
    STEP(opt_unwind_sites),
    STEP(opt_simplify),
    STEP(opt_copyelim),
    STEP(opt_inline),
    STEP(probe_step),
    STEP(opt_splitview),
    STEP(opt_unwind_sites), /* again: an inlined call that never parked leaves its test dead */
    STEP(opt_unwind_thread),
    STEP(strfuse_step),
};

static const OptStep late_steps[] = {
    STEP(opt_fieldload),
    STEP(strfuse_step), /* the simplified bodies hold `take`/`drop` of a variable's slot, which the early run does not see */
    STEP(opt_fuse_step),
    STEP(opt_lastuse), /* before exit_drops: a drop it has not moved yet would be gated, and lastuse leaves a conditional drop alone */
    STEP(opt_copyelim), /* drops hoisted into the same block as their clone (e.g. after fusion) can now be elided */
    STEP(opt_exit_drops),
    STEP(opt_unwind_pairs),
    STEP(opt_thread),
    STEP(opt_bytetake),
    STEP(opt_copyelim_takes),
    STEP(opt_simplify),
    STEP(fastpaths_step), /* with no cleanup: LLVM cleans the expansion, and the passes above never walk it */
    STEP(opt_unwind_tails), /* after the passes that inline an exit's closing work into each branch; LLVM cleans up the forwarding blocks it leaves */
};

/* Debug aid: with `MS_OPT_VERIFY` set, the module is verified after every step, so a pass that breaks it is named
 * where it ran instead of in whatever consumes the module later. */
static bool verify_each_step;

static void verify_after(MirModule *m, const char *step) {
  MirVerifyErrors errors = {0};
  if (mir_verify_module(m, false, &errors)) {
    mir_verify_errors_free(&errors);
    return;
  }
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_printf(&text, "module does not verify after the `%s` step:\n", step);
  for (size_t index = 0; index < errors.errors.len; index++) {
    mir_verify_error_text(&errors.errors.ptr[index], &text);
    ms_strbuild_append_byte(&text, '\n');
  }
  const MsSpan report = ms_strbuild_span(&text);
  (void)fwrite(report.ptr, 1, report.len, stderr);
  ms_fatal(MS_FATAL_INVARIANT, "the optimiser broke the module");
}

static void run_steps(MirModule *m, const OptStep *steps, size_t count) {
  for (size_t i = 0; i < count; i++) {
    if (opt_pass_off(steps[i].name)) {
      continue;
    }
    (void)steps[i].run(m);
    if (verify_each_step) {
      verify_after(m, steps[i].name);
    }
  }
}

bool mir_optimize(MirModule *m, bool compact, bool verify, MsStrBuild *error) {
  opt_pass_off_load();
  MsString verify_value;
  verify_each_step = ms_env_get("MS_OPT_VERIFY", &verify_value);
  m->drops_cached = true;
  m->inline_base = compact ? OPT_INLINE_COMPACT_THRESHOLD : OPT_INLINE_BASE_THRESHOLD;
  run_steps(m, early_steps, sizeof early_steps / sizeof early_steps[0]);
  /* These passes read the module but rewrite only their own function. */
  /* Every call site is final here, and `range` below is the only reader of what the step records. */
  (void)opt_entry_ranges(m);
  function_passes(m);
  run_steps(m, late_steps, sizeof late_steps / sizeof late_steps[0]);
  if (!verify) {
    return true;
  }
  MirVerifyErrors errors = {0};
  const bool ok = mir_verify_module(m, false, &errors);
  if (!ok) {
    ms_strbuild_append_text(error, "module does not verify after optimising:\n");
    for (size_t index = 0; index < errors.errors.len; index++) {
      mir_verify_error_text(&errors.errors.ptr[index], error);
      ms_strbuild_append_byte(error, '\n');
    }
  }
  mir_verify_errors_free(&errors);
  return ok;
}
