/* context.c: task stack switching, stack pool/region allocator, and dynamic stack segments. */
#include "runtime/core/scheduler.h"

#include "base/alloc.h"
#include "runtime/sys/sys.h"

#if defined(__APPLE__)
#define MS_SYM(name) "_" #name
#else
#define MS_SYM(name) #name
#endif

/* ---- architecture switch & TEB stack bounds ---- */

/* x86-64 System V (Linux, macOS). Arguments: rdi rsi rdx rcx. */
#if defined(__x86_64__) && !defined(_WIN32)

__asm__(".text\n"
        ".globl " MS_SYM(ms_ctx_switch) "\n"
        ".globl " MS_SYM(ms_ctx_trampoline) "\n"
        ".globl " MS_SYM(ms_ctx_call_on_stack) "\n"
        MS_SYM(ms_ctx_switch) ":\n"
        "  push %rbp\n  push %rbx\n  push %r12\n  push %r13\n  push %r14\n  push %r15\n"
        "  mov %rsp, (%rdi)\n"
        "  mov %rsi, %rsp\n"
        "  pop %r15\n  pop %r14\n  pop %r13\n  pop %r12\n  pop %rbx\n  pop %rbp\n"
        "  ret\n"
        MS_SYM(ms_ctx_trampoline) ":\n"
        "  xor %ebp, %ebp\n"
        "  call *%r12\n"
        "  ud2\n"
        MS_SYM(ms_ctx_call_on_stack) ":\n"
        "  .cfi_startproc\n"
        "  push %rbp\n"
        "  .cfi_def_cfa_offset 16\n"
        "  .cfi_offset %rbp, -16\n"
        "  mov %rsp, %rbp\n"
        "  .cfi_def_cfa_register %rbp\n"
        "  mov %rsp, (%rcx)\n"
        "  mov %rdi, %rsp\n"
        "  mov %rdx, %rdi\n"
        "  call *%rsi\n"
        "  mov %rbp, %rsp\n"
        "  pop %rbp\n"
        "  .cfi_def_cfa %rsp, 8\n"
        "  ret\n"
        "  .cfi_endproc\n");

uintptr_t ms_ctx_initial_sp(uint8_t *top, MsCtxEntry entry) {
  extern void ms_ctx_trampoline(void);
  enum { SAVED_WORDS = 6, R12_WORD = 3, FRAME_WORDS = SAVED_WORDS + 1 };
  uintptr_t frame[FRAME_WORDS] = {0};
  frame[R12_WORD] = (uintptr_t)entry;
  frame[SAVED_WORDS] = (uintptr_t)ms_ctx_trampoline;
  uint8_t *const start = top - sizeof frame;
  __builtin_memcpy(start, frame, sizeof frame);
  return (uintptr_t)start;
}

/* Windows x64. Arguments: rcx rdx r8 r9, then the stack; 32 bytes of shadow space at every call. A switch
 * installs the TEB stack words of the stack it enters right after the stack pointer moves: earlier, the saves
 * on the old stack could touch its guard page while the TEB describes another stack. */
#elif defined(__x86_64__) && defined(_WIN32)

__asm__(
    ".text\n"
    ".globl ms_ctx_switch\n"
    ".globl ms_ctx_trampoline\n"
    ".globl ms_ctx_call_on_stack\n"
    "ms_ctx_switch:\n"
    "  push %rbp\n  push %rbx\n  push %rdi\n  push %rsi\n  push %r12\n  push %r13\n  push %r14\n  push %r15\n"
    "  sub $160, %rsp\n"
    "  movups %xmm6, 0(%rsp)\n  movups %xmm7, 16(%rsp)\n  movups %xmm8, 32(%rsp)\n"
    "  movups %xmm9, 48(%rsp)\n  movups %xmm10, 64(%rsp)\n  movups %xmm11, 80(%rsp)\n"
    "  movups %xmm12, 96(%rsp)\n  movups %xmm13, 112(%rsp)\n  movups %xmm14, 128(%rsp)\n"
    "  movups %xmm15, 144(%rsp)\n"
    "  mov %rsp, (%rcx)\n"
    "  mov %rdx, %rsp\n"
    "  mov (%r8), %rax\n  mov %rax, %gs:0x08\n"
    "  mov 8(%r8), %rax\n  mov %rax, %gs:0x10\n"
    "  mov 16(%r8), %rax\n  mov %rax, %gs:0x1478\n"
    "  movups 0(%rsp), %xmm6\n  movups 16(%rsp), %xmm7\n  movups 32(%rsp), %xmm8\n"
    "  movups 48(%rsp), %xmm9\n  movups 64(%rsp), %xmm10\n  movups 80(%rsp), %xmm11\n"
    "  movups 96(%rsp), %xmm12\n  movups 112(%rsp), %xmm13\n  movups 128(%rsp), %xmm14\n"
    "  movups 144(%rsp), %xmm15\n"
    "  add $160, %rsp\n"
    "  pop %r15\n  pop %r14\n  pop %r13\n  pop %r12\n  pop %rsi\n  pop %rdi\n  pop %rbx\n  pop %rbp\n"
    "  ret\n"
    "ms_ctx_trampoline:\n"
    "  xor %ebp, %ebp\n"
    "  sub $32, %rsp\n"
    "  call *%r12\n"
    "  ud2\n"
    /* The fifth argument (teb) is the first stack argument: [rbp + 48] once rbp is pushed. */
    "ms_ctx_call_on_stack:\n"
    "  push %rbp\n"
    "  mov %rsp, %rbp\n"
    "  mov %rsp, (%r9)\n"
    "  mov %rcx, %rsp\n"
    "  mov 48(%rbp), %rax\n"
    "  mov (%rax), %r10\n  mov %r10, %gs:0x08\n"
    "  mov 8(%rax), %r10\n  mov %r10, %gs:0x10\n"
    "  mov 16(%rax), %r10\n  mov %r10, %gs:0x1478\n"
    "  sub $32, %rsp\n"
    "  mov %r8, %rcx\n"
    "  call *%rdx\n"
    "  mov %rbp, %rsp\n"
    "  mov 48(%rbp), %rax\n"
    "  mov 24(%rax), %r10\n  mov %r10, %gs:0x08\n"
    "  mov 32(%rax), %r10\n  mov %r10, %gs:0x10\n"
    "  mov 40(%rax), %r10\n  mov %r10, %gs:0x1478\n"
    "  pop %rbp\n"
    "  ret\n");

uintptr_t ms_ctx_initial_sp(uint8_t *top, MsCtxEntry entry) {
  extern void ms_ctx_trampoline(void);
  enum {
    VECTOR_WORDS = 20,
    SAVED_WORDS = 8,
    R12_WORD = VECTOR_WORDS + 3,
    FRAME_WORDS = VECTOR_WORDS + SAVED_WORDS + 1
  };
  uintptr_t frame[FRAME_WORDS] = {0};
  frame[R12_WORD] = (uintptr_t)entry;
  frame[FRAME_WORDS - 1] = (uintptr_t)ms_ctx_trampoline;
  uint8_t *const start = top - sizeof frame;
  __builtin_memcpy(start, frame, sizeof frame);
  return (uintptr_t)start;
}

/* AArch64: Linux, macOS and Windows share the callee-saved set. Windows (x18 is the TEB) installs the stack
 * words from x2 after a switch or jump, and in ms_ctx_call_on_stack from x4 (kept in the frame). */
#elif defined(__aarch64__)

#if defined(_WIN32)
#define MS_A64_INSTALL_X2                                                                \
  "  ldr x3, [x2]\n  str x3, [x18, #0x08]\n  ldr x3, [x2, #8]\n  str x3, [x18, #0x10]\n" \
  "  ldr x3, [x2, #16]\n  str x3, [x18, #0x1478]\n"
#define MS_A64_ENTER_X4                                                                  \
  "  ldr x9, [x4]\n  str x9, [x18, #0x08]\n  ldr x9, [x4, #8]\n  str x9, [x18, #0x10]\n" \
  "  ldr x9, [x4, #16]\n  str x9, [x18, #0x1478]\n"
#define MS_A64_LEAVE                                                                           \
  "  ldr x9, [sp, #16]\n  ldr x10, [x9, #24]\n  str x10, [x18, #0x08]\n  ldr x10, [x9, #32]\n" \
  "  str x10, [x18, #0x10]\n  ldr x10, [x9, #40]\n  str x10, [x18, #0x1478]\n"
#else
#define MS_A64_INSTALL_X2 ""
#define MS_A64_ENTER_X4 ""
#define MS_A64_LEAVE ""
#endif

#define MS_A64_SAVE                                                                   \
  "  sub sp, sp, #160\n"                                                              \
  "  stp x29, x30, [sp, #0]\n  stp x19, x20, [sp, #16]\n  stp x21, x22, [sp, #32]\n"  \
  "  stp x23, x24, [sp, #48]\n  stp x25, x26, [sp, #64]\n  stp x27, x28, [sp, #80]\n" \
  "  stp d8, d9, [sp, #96]\n  stp d10, d11, [sp, #112]\n  stp d12, d13, [sp, #128]\n" \
  "  stp d14, d15, [sp, #144]\n"
#define MS_A64_RESTORE                                                                \
  "  ldp x29, x30, [sp, #0]\n  ldp x19, x20, [sp, #16]\n  ldp x21, x22, [sp, #32]\n"  \
  "  ldp x23, x24, [sp, #48]\n  ldp x25, x26, [sp, #64]\n  ldp x27, x28, [sp, #80]\n" \
  "  ldp d8, d9, [sp, #96]\n  ldp d10, d11, [sp, #112]\n  ldp d12, d13, [sp, #128]\n" \
  "  ldp d14, d15, [sp, #144]\n  add sp, sp, #160\n"

__asm__(".text\n"
        ".globl " MS_SYM(ms_ctx_switch) "\n"
        ".globl " MS_SYM(ms_ctx_trampoline) "\n"
        ".globl " MS_SYM(ms_ctx_call_on_stack) "\n"
        MS_SYM(ms_ctx_switch) ":\n"
        MS_A64_SAVE
        "  mov x3, sp\n"
        "  str x3, [x0]\n"
        "  mov sp, x1\n"
        MS_A64_INSTALL_X2
        MS_A64_RESTORE
        "  ret\n"
        MS_SYM(ms_ctx_trampoline) ":\n"
        "  mov x29, #0\n"
        "  blr x19\n"
        "  brk #0\n"
        MS_SYM(ms_ctx_call_on_stack) ":\n"
        "  .cfi_startproc\n"
        "  stp x29, x30, [sp, #-32]!\n"
        "  .cfi_def_cfa_offset 32\n"
        "  .cfi_offset x29, -32\n"
        "  .cfi_offset x30, -24\n"
        "  str x4, [sp, #16]\n"
        "  mov x29, sp\n"
        "  .cfi_def_cfa_register x29\n"
        "  mov x9, sp\n"
        "  str x9, [x3]\n"
        "  mov sp, x0\n"
        MS_A64_ENTER_X4
        "  mov x0, x2\n"
        "  blr x1\n"
        "  mov sp, x29\n"
        MS_A64_LEAVE
        "  ldp x29, x30, [sp], #32\n"
        "  .cfi_def_cfa sp, 0\n"
        "  ret\n"
        "  .cfi_endproc\n");

uintptr_t ms_ctx_initial_sp(uint8_t *top, MsCtxEntry entry) {
  extern void ms_ctx_trampoline(void);
  enum { FRAME_WORDS = 20, LINK_WORD = 1, X19_WORD = 2 };
  uintptr_t frame[FRAME_WORDS] = {0};
  frame[X19_WORD] = (uintptr_t)entry;
  frame[LINK_WORD] = (uintptr_t)ms_ctx_trampoline;
  uint8_t *const start = top - sizeof frame;
  __builtin_memcpy(start, frame, sizeof frame);
  return (uintptr_t)start;
}

#else
#error "src/runtime/core/context.c: tasks need an assembly switch for this target (x86-64 or AArch64)"
#endif

void ms_ctx_teb_stack(uintptr_t out[MS_CTX_TEB_WORDS]) {
  out[0] = out[1] = out[2] = 0;
#if defined(_WIN32) && defined(__x86_64__)
  __asm__ volatile("movq %%gs:0x08, %0" : "=r"(out[0]));
  __asm__ volatile("movq %%gs:0x10, %0" : "=r"(out[1]));
  __asm__ volatile("movq %%gs:0x1478, %0" : "=r"(out[2]));
#elif defined(_WIN32) && defined(__aarch64__)
  __asm__ volatile("ldr %0, [x18, #0x08]" : "=r"(out[0]));
  __asm__ volatile("ldr %0, [x18, #0x10]" : "=r"(out[1]));
  __asm__ volatile("ldr %0, [x18, #0x1478]" : "=r"(out[2]));
#endif
}

/* ---- stack pool, regions, and region cell ---- */

enum { STACK_RESERVE_MIN = 64 << 10, STACK_RESERVE_MAX = 1 << 20, STACK_RECURSION_MAX = 256 << 20 };

void ms_stack_publish(uint8_t *inside, void *header, uintptr_t limit) {
  uint8_t *const region_end = inside + (MS_STACK_REGION - ((uintptr_t)inside & (MS_STACK_REGION - 1)));
  __builtin_memcpy(region_end - MS_STACK_CELL_HDR, &header, sizeof header);
  __builtin_memcpy(region_end - MS_STACK_CELL_LIMIT, &limit, sizeof limit);
}

uintptr_t ms_stack_limit(uintptr_t low, uintptr_t high) {
  if (low == 0 || high <= low) {
    return 0;
  }
  uintptr_t start = high - low > STACK_RECURSION_MAX ? high - STACK_RECURSION_MAX : low;
  uintptr_t reserve = (high - start) / 8;
  if (reserve < STACK_RESERVE_MIN) {
    reserve = STACK_RESERVE_MIN;
  } else if (reserve > STACK_RESERVE_MAX) {
    reserve = STACK_RESERVE_MAX;
  }
  return start + reserve;
}

static uint8_t *top_pointer(uint8_t *base, size_t length) {
  return base + (length == MS_STACK_REGION ? MS_STACK_REGION - MS_STACK_PAGE : length);
}

uintptr_t ms_stack_top(const uint8_t *base, size_t length) {
  return (uintptr_t)base + (length == MS_STACK_REGION ? MS_STACK_REGION - MS_STACK_PAGE : length);
}

static uint8_t *map_region(MsStacks *stacks) {
  uint8_t *const base = ms_sys_map_region(MS_STACK_REGION);
  if (base == NULL) {
    return NULL;
  }
  if (!ms_sys_commit(base + MS_STACK_REGION - MS_STACK_PAGE, MS_STACK_PAGE)) {
    ms_sys_unmap(base, MS_STACK_REGION);
    return NULL;
  }
  ms_region_list_push(&stacks->regions, base);
  return base;
}

static uint8_t *take_slot(MsStacks *stacks) {
  if (stacks->carve == stacks->carve_end) {
    uint8_t *const region = map_region(stacks);
    if (region == NULL) {
      return NULL;
    }
    stacks->carve = region;
    stacks->carve_end = region + MS_STACK_SLOTS_PER_REGION * MS_STACK_SLOT;
  }
  uint8_t *const slot = stacks->carve;
  stacks->carve += MS_STACK_SLOT;
  return slot;
}

bool ms_stacks_acquire(MsStacks *stacks, size_t length, uint8_t **base) {
  for (size_t at = stacks->pool.len; at > 0; at--) {
    const size_t index = at - 1;
    if (stacks->pool.ptr[index].length != length) {
      continue;
    }
    *base = stacks->pool.ptr[index].base;
    stacks->pool.ptr[index] = stacks->pool.ptr[--stacks->pool.len];
    if (stacks->pool_clean > index) {
      stacks->pool_clean = index;
    }
    return true;
  }
  uint8_t *const fresh = length == MS_STACK_REGION ? map_region(stacks) : take_slot(stacks);
  if (fresh == NULL || !ms_sys_guard(fresh, MS_STACK_GUARD)) {
    return false;
  }
  *base = fresh;
  return true;
}

void ms_stacks_release(MsStacks *stacks, uint8_t *base, size_t length) {
  ms_stack_pool_push(&stacks->pool, (MsStackEntry){.base = base, .length = length});
}

void ms_stacks_trim(MsStacks *stacks, size_t warm) {
  const size_t end = stacks->pool.len > warm ? stacks->pool.len - warm : 0;
  for (size_t at = stacks->pool_clean; at < end; at++) {
    const MsStackEntry entry = stacks->pool.ptr[at];
    const size_t used = (size_t)(ms_stack_top(entry.base, entry.length) - (uintptr_t)entry.base);
    ms_sys_release(entry.base + MS_STACK_GUARD, used - MS_STACK_GUARD);
  }
  if (stacks->pool_clean < end) {
    stacks->pool_clean = end;
  }
}

void ms_stacks_destroy(MsStacks *stacks) {
  for (size_t i = 0; i < stacks->regions.len; i++) {
    ms_sys_unmap(stacks->regions.ptr[i], MS_STACK_REGION);
  }
  ms_region_list_free(&stacks->regions);
  ms_stack_pool_free(&stacks->pool);
  *stacks = (MsStacks){0};
}

bool ms_stack_commit_top(uint8_t *base, size_t length) {
  uint8_t *const top = top_pointer(base, length);
  return ms_sys_commit(top - MS_STACK_INITIAL_COMMIT, MS_STACK_INITIAL_COMMIT) &&
         ms_sys_commit_guard(top - MS_STACK_INITIAL_COMMIT - MS_STACK_PAGE);
}

bool ms_stack_prepare(uint8_t *base, size_t length, MsCtxEntry entry, MsStackBounds *bounds) {
  if (!ms_stack_commit_top(base, length)) {
    return false;
  }
  uint8_t *const top = top_pointer(base, length);
  bounds->low = (uintptr_t)base + MS_STACK_GUARD;
  bounds->high = (uintptr_t)top;
  bounds->sp = ms_ctx_initial_sp(top, entry);
  return true;
}

/* ---- segmented stacks ---- */

enum {
  CHAIN_CELL_WORDS = 4,
  CHAIN_CELL_BYTES = CHAIN_CELL_WORDS * sizeof(uintptr_t),
  MAX_SEGMENTS = (int)(MS_STACK_REGION / MS_STACK_SLOT) - 1,
  MS_STACK_NATIVE_ROOM = 64 * 1024,
};

typedef struct SegmentBounds {
  uintptr_t low, high, chain;
} SegmentBounds;

static SegmentBounds segment_bounds(const MsTask *task, uint32_t segment) {
  if (segment == 0) {
    return (SegmentBounds){.low = (uintptr_t)task->stack + MS_STACK_GUARD,
                           .high = ms_stack_top(task->stack, task->stack_length),
                           .chain = 0};
  }
  const uintptr_t base = (uintptr_t)task->extra->segments.ptr[segment - 1];
  const uintptr_t top = base + MS_STACK_SLOT - CHAIN_CELL_BYTES;
  return (SegmentBounds){.low = base + MS_STACK_GUARD, .high = top, .chain = top};
}

static void set_segment_state(MsUnwind *unwind, SegmentBounds bounds) {
  unwind->stack_low = bounds.low;
  unwind->stack_high = bounds.high;
  unwind->stack_chain = bounds.chain;
}

void ms_task_publish_limit(void) {
  MsTask *const task = ms_task_running();
  if (task->stack == NULL) {
    return;
  }
  uint8_t *const base = task->segment == 0 ? task->stack : task->extra->segments.ptr[task->segment - 1];
  ms_stack_publish(base, &task->unwind.hdr, task->unwind.hdr.limit);
}

MsTaskStatus ms_task_grow(void (*shim)(void *), void *block) {
  MsSched *const sched = ms_sched();
  MsTask *const task = ms_task_running();
  MsUnwind *const unwind = &task->unwind;
  const uint32_t k = task->segment + 1;
  if (task->stack == NULL || task->stack_length == MS_STACK_REGION || k > (uint32_t)MAX_SEGMENTS) {
    return MS_TASK_STACK_OVERFLOW;
  }
  if (task->extra == NULL) {
    task->extra = ms_alloc_zeroed(sizeof *task->extra);
  }
  if (task->extra->segments.len < k) {
    uint8_t *seg = NULL;
    if (!ms_stacks_acquire(&sched->stacks, MS_STACK_SLOT, &seg)) {
      return MS_TASK_STACK_OVERFLOW;
    }
    ms_segment_list_push(&task->extra->segments, seg);
  }
  uint8_t *const base = task->extra->segments.ptr[k - 1];
  if (!ms_stack_commit_top(base, MS_STACK_SLOT)) {
    return MS_TASK_STACK_OVERFLOW;
  }
  const SegmentBounds bounds = segment_bounds(task, k);
  const SegmentBounds previous = {.low = unwind->stack_low, .high = unwind->stack_high, .chain = unwind->stack_chain};
  const uintptr_t chain_cell[CHAIN_CELL_WORDS] = {previous.low, previous.high, previous.chain, 0};
  __builtin_memcpy(base + MS_STACK_SLOT - CHAIN_CELL_BYTES, chain_cell, sizeof chain_cell);
  const uintptr_t outer_limit = unwind->hdr.limit;
  unwind->hdr.limit = ms_stack_limit(bounds.low, bounds.high);
  ms_stack_publish(base, &unwind->hdr, unwind->hdr.limit);
  set_segment_state(unwind, bounds);
  task->segment = k;
  uintptr_t teb[2 * MS_CTX_TEB_WORDS] = {0};
  const uintptr_t top = (uintptr_t)base + MS_STACK_SLOT;
  teb[0] = top;
  teb[1] = top - MS_STACK_INITIAL_COMMIT;
  teb[2] = (uintptr_t)base;
  ms_ctx_teb_stack(&teb[MS_CTX_TEB_WORDS]);
  MsTebWords words;
  __builtin_memcpy(words.words, &teb[MS_CTX_TEB_WORDS], sizeof words.words);
  ms_teb_list_push(&task->extra->segment_teb, words);
  uintptr_t left_at = 0;
  ms_ctx_call_on_stack(bounds.high, shim, block, &left_at, teb);
  task->segment = k - 1;
  task->extra->segment_teb.len = k - 1;
  unwind->hdr.limit = outer_limit;
  ms_task_publish_limit();
  set_segment_state(unwind, previous);
  return MS_TASK_OK;
}

void ms_ctx_run_on_slot(uint8_t *base, void (*function)(void *), void *argument) {
  uintptr_t teb[2 * MS_CTX_TEB_WORDS] = {0};
  const uintptr_t top = ms_stack_top(base, MS_STACK_SLOT);
  teb[0] = top;
  teb[1] = top - MS_STACK_INITIAL_COMMIT;
  teb[2] = (uintptr_t)base;
  ms_ctx_teb_stack(&teb[MS_CTX_TEB_WORDS]);
  uintptr_t left_at = 0;
  ms_ctx_call_on_stack(top, function, argument, &left_at, teb);
}

typedef struct StackCall {
  void (*fn)(void *);
  void *arg;
} StackCall;

static void run_stack_call(void *block) {
  const StackCall *call = block;
  call->fn(call->arg);
}

bool ms_stack_low(void) {
  const uintptr_t limit = ms_task_running()->unwind.hdr.limit;
  return limit != 0 && (uintptr_t)__builtin_frame_address(0) - limit <= MS_STACK_NATIVE_ROOM;
}

void ms_stack_call(void (*fn)(void *), void *arg) {
  if (!ms_stack_low()) {
    fn(arg);
    return;
  }
  StackCall *call = ms_alloc(sizeof *call);
  *call = (StackCall){.fn = fn, .arg = arg};
  if (ms_task_grow(run_stack_call, call) != MS_TASK_OK) {
    ms_fault_text(MS_FAULT_KIND_STACK_OVERFLOW, "stack overflow: recursion too deep or stack frames too large");
  }
  ms_free(call);
}
