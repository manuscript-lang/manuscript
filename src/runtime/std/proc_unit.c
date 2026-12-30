#define _POSIX_C_SOURCE 200809L
/* Model exit delivery directly so wait visibility never depends on PIDs or timing. */
#include <stdio.h>
#include "abi/status.h"
#include "runtime/std/proc_internal.h"

static int failures;
#define CHECK(condition)                                                    \
  do {                                                                      \
    if (!(condition)) {                                                     \
      (void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
      failures++;                                                           \
    }                                                                       \
  } while (0)

int main(void) {
  MsChild first = {0}, second = {0};
  CHECK(uv_mutex_init(&first.lock) == 0);
  CHECK(uv_mutex_init(&second.lock) == 0);
  MsErr err = {0};
  int64_t code = -1;
  CHECK(msstd_process_subprocess_get(&first, 4) == 0);
  CHECK(msstd_process_subprocess_wait(&first, 1, 0, &code, &err) == MS_STATUS_TIMED_OUT);
  ms_err_release(&err);
  CHECK(msstd_process_subprocess_get(&first, 4) == 0);

  /* These are the fields on_child_exit publishes while holding the child mutex. */
  first.exited = true;
  first.code = 7;
  first.max_resident = 8192;
  second.exited = true;
  second.code = 0;
  second.max_resident = 4096;
  CHECK(msstd_process_subprocess_get(&first, 4) == 0);
  CHECK(msstd_process_subprocess_wait(&first, 1, -1, &code, &err) == MS_STATUS_INVALID_INPUT);
  ms_err_release(&err);
  CHECK(msstd_process_subprocess_get(&first, 4) == 0);
  CHECK(msstd_process_subprocess_wait(&first, 0, 0, &code, &err) == MS_STATUS_OK);
  CHECK(code == 7);
  CHECK(msstd_process_subprocess_get(&first, 4) == 8192);
  CHECK(msstd_process_subprocess_wait(&first, 1, -1, &code, &err) == MS_STATUS_INVALID_INPUT);
  ms_err_release(&err);
  CHECK(msstd_process_subprocess_get(&first, 4) == 8192);
  CHECK(msstd_process_subprocess_get(&second, 4) == 0);
  CHECK(msstd_process_subprocess_wait(&first, 0, 0, &code, &err) == MS_STATUS_OK);
  CHECK(code == 7 && msstd_process_subprocess_get(&first, 4) == 8192);
  CHECK(msstd_process_subprocess_wait(&first, 1, INT64_MAX, &code, &err) == MS_STATUS_OK);
  CHECK(code == 7);
  CHECK(msstd_process_subprocess_wait(&second, 0, 0, &code, &err) == MS_STATUS_OK);
  CHECK(code == 0 && msstd_process_subprocess_get(&second, 4) == 4096);
  CHECK(msstd_process_subprocess_get(&first, 4) == 8192);
  ms_err_release(&err);
  ms_err_set_span(NULL, ms_span_of_text("ignored"));
  ms_err_set(NULL, ms_string_from_span(ms_span_of_text("ignored")));
  ms_err_release(NULL);
  MsBytes empty = {.len = 1};
  ms_err_take(NULL, &empty);
  CHECK(empty.ptr == NULL && empty.len == 0);
  uv_mutex_destroy(&first.lock);
  uv_mutex_destroy(&second.lock);
  return failures != 0;
}
