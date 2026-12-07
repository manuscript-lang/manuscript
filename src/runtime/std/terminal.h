/* runtime/std/terminal.h: the raw terminal of @std/io. libuv's uv_tty does the terminal work on every platform: raw mode
 * and its restore, the window size, and writes that Windows consoles understand. Reading is one libuv loop per terminal
 * that runs on a pool thread for the length of one wait, so a task that waits for a key parks no scheduler thread
 * (terminal_read.c). Decoding keys and pastes from the text is Manuscript (src/stdlib/cli/terminal.ms).
 *
 * One raw terminal holds the host terminal at a time. Closing it (explicitly, by the last handle's drop, or at process
 * exit) writes the text the program registered (leaving the alternate screen and so on) and puts the saved settings
 * back. Natives return a status (MS_STATUS_*); a stop request ends a wait by cancelling the task. */
#ifndef MS_RUNTIME_STD_TERMINAL_H
#define MS_RUNTIME_STD_TERMINAL_H

#include "abi/status.h"
#include "base/desc.h"
#include "base/string.h"

typedef struct MsTerminalCapabilities {
  uint8_t input_is_terminal;
  uint8_t output_is_terminal;
  uint8_t error_is_terminal;
  uint8_t raw_mode;
  uint8_t resize_events;
  int64_t colors;
} MsTerminalCapabilities;

_Static_assert(sizeof(MsTerminalCapabilities) == 16 && offsetof(MsTerminalCapabilities, colors) == 8,
               "NativeTerminalCapabilities layout");

typedef struct MsTerminalSize {
  int64_t columns;
  int64_t rows;
} MsTerminalSize;

_Static_assert(sizeof(MsTerminalSize) == 16, "NativeTerminalSize layout");

/* Reports terminal availability and color support (0, 16, 256 or 16777216) in one call. */
void msstd_terminal_capabilities(MsTerminalCapabilities *out);

/* The size of the terminal behind standard output: not a terminal, or unsupported, or OK with columns and rows. */
uint8_t msstd_terminal_size(MsTerminalSize *out);

/* Puts the terminal in raw mode: not a terminal, busy (one raw terminal at a time), or a handle. */
uint8_t msstd_terminal_raw_mode(MsObj **out, MsString *err);
/* Another handle on the same raw terminal; the last handle's drop closes it. */
MsObj *msstd_terminal_raw_terminal_share(const MsObj *handle);
void msstd_terminal_raw_terminal_close(const MsObj *handle);
/* The text written when the terminal closes. */
void msstd_terminal_raw_terminal_set_restore(const MsObj *handle, const MsString *text);
uint8_t msstd_terminal_raw_terminal_size(const MsObj *handle, MsTerminalSize *out);
uint8_t msstd_terminal_raw_terminal_write(const MsObj *handle, const MsString *text, MsString *err);
/* Waits for input: OK with decoded text in `out`, NONE (nothing came: a resize, or `quick` ran out), CLOSED, or
 * TIMED_OUT. `quick` ends the wait after 40 ms, which resolves a lone escape byte. */
uint8_t msstd_terminal_raw_terminal_read(const MsObj *handle, uint8_t quick, MsString *out);

#endif
