// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	CInt from "@std/c.ms",

	RawBuf, msrt_bytes_adopt from "@std/internal/c/bytes.ms",
	msstd_process_environment_is_set,
	msstd_process_environment_map from "@std/internal/process/env.ms",
	msstd_system_os, msstd_uv_fail from "@std/internal/process/system.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
)

// The runtime handle behind a `RawTerminal`.
export extern type NativeRawTerminal

// Terminal availability and color support returned by the runtime.
export type NativeTerminalCapabilities {
	input_is_terminal, output_is_terminal, error_is_terminal, raw_mode, resize_events Bool
	colors Int
}

// Terminal dimensions returned by the runtime.
export type NativeTerminalSize {
	columns, rows UInt
}

extern fn uv_guess_handle(fd CInt) CInt

// `uv_handle_type` of a terminal in libuv's stable public enumeration.
UV_TTY CInt := 14

// Which of standard input, output and error are terminals: bit 0, 1 and 2.
fn msstd_terminal_tty_bits() Int {
	var bits = 0
	if uv_guess_handle(0) == UV_TTY { bits |= 1 }
	if uv_guess_handle(1) == UV_TTY { bits |= 2 }
	if uv_guess_handle(2) == UV_TTY { bits |= 4 }
	return bits
}

extern fn ms_stdout_flush() Void

extern fn ms_sys_fs_redirect_null(which CInt) CInt

export fn msstd_io_redirect_null(which Int) Void! {
	if which < 0 or which >= 3 {
		return error(invalid_input())
	}

	ms_stdout_flush()

	code := ms_sys_fs_redirect_null(which.to_int32() or 0)
	if code != 0 {
		msstd_uv_fail(code.to_int(), "redirect", "standard stream")?
	}
}

export extern fn msstd_io_stdout_status(flush Bool) Void!

export extern fn msstd_terminal_raw_mode() NativeRawTerminal!

// The value of environment variable `name`, looked up case-insensitively on Windows;
// null when it is unset.
fn env_text(name &String, win Bool) String? {
	env := msstd_process_environment_map()
	if env.is_error() { return null }

	var found String? = null

	for entry in env.get() {
		key := if win { entry.key.upper() } else { entry.key.clone() }
		if key == name { found = entry.value.clone() }
	}

	return found
}

// The number of colors a terminal named `term` shows, given `COLORTERM`
// (`has_colorterm` says whether it was set at all).
fn color_depth(win Bool, term, colorterm &String, has_colorterm Bool) Int {
	if term == "dumb" { return 0 }
	if win {
		return if not has_colorterm and term.contains(
			"256color"
		) { 256 } else { 16777216 }
	}
	if colorterm == "truecolor" or colorterm == "24bit" { return 16777216 }

	return if term.contains("256color") { 256 } else { 16 }
}

export fn msstd_terminal_capabilities() NativeTerminalCapabilities {
	bits := msstd_terminal_tty_bits()
	in_tty := (bits & 1) != 0
	out_tty := (bits & 2) != 0
	err_tty := (bits & 4) != 0
	raw := in_tty and out_tty
	var colors = 0

	if out_tty and not msstd_process_environment_is_set("NO_COLOR") {
		win := msstd_system_os() == 2
		colorterm := env_text("COLORTERM", win)
		has_colorterm := colorterm != null
		colors = color_depth(
			win, env_text("TERM", win) or "", colorterm or "", has_colorterm
		)
	}

	return NativeTerminalCapabilities(
		input_is_terminal: in_tty, output_is_terminal: out_tty,
		error_is_terminal: err_tty, raw_mode: raw, resize_events: raw, colors: colors
	)
}

export extern fn msstd_terminal_size() NativeTerminalSize!

export extern fn msstd_terminal_raw_terminal_close(handle NativeRawTerminal) Void

export extern fn msstd_terminal_raw_terminal_share(
	handle NativeRawTerminal
) NativeRawTerminal

extern fn ms_terminal_read_bytes(handle NativeRawTerminal, quick Bool) RawBuf?!

// The next bytes typed on the terminal, null when a quick read found none.
export fn msstd_terminal_raw_terminal_read_bytes(
	handle &NativeRawTerminal, quick Bool
) Bytes?! {
	raw := ms_terminal_read_bytes(handle, quick)?
	if raw == null { return ok(null) }

	return ok(msrt_bytes_adopt(raw.ptr, raw.len, raw.cap))
}

export extern fn msstd_terminal_raw_terminal_set_restore(
	handle NativeRawTerminal, text String
) Void

export extern fn msstd_terminal_raw_terminal_size(
	handle NativeRawTerminal
) NativeTerminalSize!

export extern fn msstd_terminal_raw_terminal_write(
	handle NativeRawTerminal, text String
) Void!
