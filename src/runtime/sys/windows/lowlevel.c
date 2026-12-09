/* Windows low-level primitives without <windows.h>: virtual memory, stack unwinding, fault reporting, stdout, and yield. */
#include <stdatomic.h>

#include "runtime/sys/sys.h"
#include "runtime/sys/windows/context.h"
#include "runtime/sys/windows/winapi.h"

// NOLINTBEGIN(readability-identifier-naming): Win32 and CRT names
MS_WINAPI uintptr_t GetStdHandle(uint32_t which);
MS_WINAPI int WriteFile(uintptr_t file, const void *buffer, uint32_t count, uint32_t *written, void *overlapped);
MS_WINAPI uintptr_t GetCurrentProcess(void);
MS_WINAPI int TerminateProcess(uintptr_t process, uint32_t status);
MS_WINAPI uint32_t GetEnvironmentVariableW(const uint16_t *name, uint16_t *buffer, uint32_t capacity);
MS_WINAPI uintptr_t CreateFileW(const uint16_t *path, uint32_t access, uint32_t share, void *security,
                                uint32_t disposition, uint32_t attributes, uintptr_t template_file);
MS_WINAPI int CloseHandle(uintptr_t handle);
MS_WINAPI void RtlCaptureContext(void *context);
MS_WINAPI void *RtlLookupFunctionEntry(uintptr_t pc, uintptr_t *image, void *history);
MS_WINAPI void *RtlVirtualUnwind(uint32_t kind, uintptr_t image, uintptr_t pc, void *entry, void *context,
                                 void **handler_data, uintptr_t *establisher, void *pointers);
MS_WINAPI void GetCurrentThreadStackLimits(uintptr_t *low, uintptr_t *high);
extern int _setmode(int fd, int mode);
extern int _write(int fd, const void *buffer, unsigned count);
// NOLINTEND(readability-identifier-naming)

/* ---- virtual memory ---- */

#define MEM_COMMIT 0x1000
#define MEM_RESERVE 0x2000
#define MEM_DECOMMIT 0x4000
#define MEM_RELEASE 0x8000
#define PAGE_NOACCESS 0x01
#define PAGE_READWRITE 0x04
#define PAGE_GUARD 0x100
#define REGION_BASE ((uintptr_t)0x200000000000)
#define REGION_WINDOW ((uintptr_t)0x400000000000)

static _Atomic size_t next_region;

void *ms_sys_map_anon(size_t len) { return VirtualAlloc(NULL, len, MEM_RESERVE, PAGE_NOACCESS); }

void *ms_sys_map_region(size_t len) {
  const size_t slots = REGION_WINDOW / len;
  for (size_t attempt = 0; attempt < slots; attempt++) {
    const size_t slot = next_region++ % slots;
    void *const region = VirtualAlloc((void *)(REGION_BASE + slot * len), len, MEM_RESERVE,
                                      PAGE_NOACCESS);  // NOLINT(performance-no-int-to-ptr)
    if (region != NULL) return region;
  }
  return NULL;
}

bool ms_sys_guard(void *p, size_t len) {
  (void)p;
  (void)len;
  return true;
}  // NOLINT(readability-non-const-parameter)

static uintptr_t stack_limit(void) {
  uintptr_t limit = 0;
#if defined(__x86_64__)
  __asm__ volatile("movq %%gs:0x10, %0" : "=r"(limit));
#elif defined(__aarch64__)
  __asm__ volatile("ldr %0, [x18, #0x10]" : "=r"(limit));
#else
#error "unsupported Windows architecture"
#endif
  return limit;
}

static void set_stack_limit(uintptr_t v) {
#if defined(__x86_64__)
  __asm__ volatile("movq %0, %%gs:0x10" : : "r"(v));
#else
  __asm__ volatile("str %0, [x18, #0x10]" : : "r"(v));
#endif
}

/* Restoring StackLimit preserves the caller stack's guard when placing one on another task stack. */
bool ms_sys_commit_guard(void *p) {
  const uintptr_t limit = stack_limit();
  const bool ok = VirtualAlloc(p, 4096, MEM_COMMIT, PAGE_READWRITE | PAGE_GUARD) != NULL;
  set_stack_limit(limit);
  return ok;
}

bool ms_sys_commit(void *p, size_t len) { return VirtualAlloc(p, len, MEM_COMMIT, PAGE_READWRITE) != NULL; }
void ms_sys_release(void *p, size_t len) { VirtualFree(p, len, MEM_DECOMMIT); }
void ms_sys_unmap(void *p, size_t len) {
  (void)len;
  VirtualFree(p, 0, MEM_RELEASE);
}
void ms_sys_yield(void) { SwitchToThread(); }

/* ---- stack walking ---- */

bool ms_sys_frame_pointer_chain(void) { return false; }

static bool unwind_leaf(Context *regs, uintptr_t high) {
#if defined(__x86_64__)
  const uintptr_t sp = context_word(regs, CONTEXT_SP);
  if (sp + sizeof(uintptr_t) > high) return false;
  const uintptr_t pc = *(const uintptr_t *)(const void *)sp;  // NOLINT(performance-no-int-to-ptr)
  const uintptr_t next = sp + sizeof(uintptr_t);
  __builtin_memcpy(regs->bytes + CONTEXT_PC, &pc, sizeof pc);
  __builtin_memcpy(regs->bytes + CONTEXT_SP, &next, sizeof next);
  return true;
#else
  const uintptr_t pc = context_word(regs, CONTEXT_LR);
  (void)high;
  __builtin_memcpy(regs->bytes + CONTEXT_PC, &pc, sizeof pc);
  return true;
#endif
}

void ms_sys_unwind(bool (*visit)(uintptr_t, void *), void *context, size_t max_frames) {
  Context here = {0};
  RtlCaptureContext(here.bytes);
  uintptr_t low = 0, high = 0;
  GetCurrentThreadStackLimits(&low, &high);
  for (size_t step = 0; step <= max_frames; step++) {
    const uintptr_t pc = context_word(&here, CONTEXT_PC), sp = context_word(&here, CONTEXT_SP);
    if (pc == 0 || sp < low || sp >= high || sp % sizeof(uintptr_t) != 0) return;
    uintptr_t image = 0;
    void *const entry = RtlLookupFunctionEntry(pc, &image, NULL);
    if (entry != NULL) {
      void *handler_data = NULL;
      uintptr_t establisher = 0;
      (void)RtlVirtualUnwind(0, image, pc, entry, here.bytes, &handler_data, &establisher, NULL);
    } else if (step != 0 || !unwind_leaf(&here, high)) {
      return;
    }
    const uintptr_t next_pc = context_word(&here, CONTEXT_PC), next_sp = context_word(&here, CONTEXT_SP);
    if (next_pc == 0 || next_sp <= sp || !visit(next_pc, context)) return;
  }
}

/* ---- fault reporting, stdout, and process-wide stream policy ---- */

enum {
  GENERIC_WRITE = 0x40000000,
  FILE_SHARE_READ = 1,
  CREATE_ALWAYS = 2,
  FILE_ATTRIBUTE_NORMAL = 0x80,
  PATH_CAPACITY = 2048,
  STDOUT_FD = 1,
  STDERR_FD = 2,
  MODE_BINARY = 0x8000,
  WRITE_FAILED = 5,
  WRITE_CHUNK = 1 << 30
};
#define INVALID_HANDLE ((uintptr_t) - 1)
#define STD_ERROR_HANDLE ((uint32_t) - 12)

static void write_all(uintptr_t handle, MsSpan bytes) {
  for (size_t done = 0; done < bytes.len;) {
    const size_t left = bytes.len - done;
    const uint32_t chunk = left > UINT32_MAX ? UINT32_MAX : (uint32_t)left;
    uint32_t written = 0;
    if (WriteFile(handle, bytes.ptr + done, chunk, &written, NULL) == 0 || written == 0) return;
    done += written;
  }
}

void ms_sys_stderr_write(MsSpan bytes) { write_all(GetStdHandle(STD_ERROR_HANDLE), bytes); }

void ms_sys_fault_record_write(MsSpan bytes) {
  static const uint16_t name[] = {'M', 'S', '_', 'F', 'A', 'U', 'L', 'T', '_', 'R', 'E', 'C', 'O', 'R', 'D', 0};
  uint16_t path[PATH_CAPACITY];
  const uint32_t length = GetEnvironmentVariableW(name, path, PATH_CAPACITY);
  if (length == 0 || length >= PATH_CAPACITY) return;
  const uintptr_t handle =
      CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
  if (handle == INVALID_HANDLE) return;
  write_all(handle, bytes);
  (void)CloseHandle(handle);
}

void ms_sys_exit_now(int status) {
  (void)TerminateProcess(GetCurrentProcess(), (uint32_t)status);
  for (;;) {
  }
}

void ms_sys_stdout_prepare(void) {
  (void)_setmode(STDOUT_FD, MODE_BINARY);
  (void)_setmode(STDERR_FD, MODE_BINARY);
}

int ms_sys_stdout_write(MsSpan bytes) {
  for (size_t done = 0; done < bytes.len;) {
    const size_t left = bytes.len - done;
    const int count = _write(STDOUT_FD, bytes.ptr + done, (unsigned)(left < WRITE_CHUNK ? left : WRITE_CHUNK));
    if (count <= 0) return WRITE_FAILED;
    done += (size_t)count;
  }
  return 0;
}

void ms_sys_ignore_broken_pipe(void) {}
void ms_sys_standard_streams_open(void) {}
