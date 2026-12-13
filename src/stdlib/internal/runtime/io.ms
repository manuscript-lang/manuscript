// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",

	ms_host_fail, msstd_process_environment_map from "@std/internal/abi/process.ms",
	ms_host_tty_bits, ms_stdout_flush, ms_sys_fs_redirect_null,
	ms_terminal_raw_terminal_free,
	ms_terminal_read_bytes from "@std/internal/abi/runtime.ms",
	msrt_bytes_adopt from "@std/internal/c/memory.ms",
	msstd_process_environment_is_set,
	msstd_system_is_windows from "@std/internal/process/process.ms",
)

// The runtime handle behind a `RawTerminal`.
export extern type NativeRawTerminalRaw

export type NativeRawTerminal {
	raw Ptr[NativeRawTerminalRaw]?
}

fn move NativeRawTerminal.drop() Void {
	ms_terminal_raw_terminal_free(self.raw)
}

// Terminal availability and color support returned by the runtime.
type NativeTerminalCapabilities {
	input_is_terminal, output_is_terminal, error_is_terminal, raw_mode, resize_events Bool
	colors Int
}

// Terminal dimensions returned by the runtime.
export type NativeTerminalSize {
	columns, rows UInt
}

export fn msstd_io_redirect_null(which Int) Void! {
	ms_stdout_flush()

	code := ms_sys_fs_redirect_null(which.to_int32_wrapping())
	if code != 0 {
		ms_host_fail(code.to_int(), "redirect", "standard stream")?
	}
}

// The value of environment variable `name`, looked up case-insensitively on Windows;
// null when it is unset.
fn env_text(name &String, win Bool) String? {
	env := msstd_process_environment_map()
	if env.is_error() { return null }

	for entry in env.get() {
		key := if win { entry.key.upper() } else { entry.key.clone() }
		if key == name { return entry.value.clone() }
	}

	return null
}

// The number of colors a terminal named `term` shows, given `COLORTERM`
// (`has_colorterm` says whether it was set at all).
fn color_depth(win Bool, term &String, colorterm &String?) Int {
	if term == "dumb" { return 0 }
	if win {
		return if colorterm == null and term.contains(
			"256color"
		) { 256 } else { 16777216 }
	}
	if colorterm == "truecolor" or colorterm == "24bit" { return 16777216 }

	return if term.contains("256color") { 256 } else { 16 }
}

export fn msstd_terminal_capabilities() NativeTerminalCapabilities {
	bits := ms_host_tty_bits()
	in_tty := (bits & 1) != 0
	out_tty := (bits & 2) != 0
	err_tty := (bits & 4) != 0
	raw := in_tty and out_tty
	var colors = 0

	if out_tty and not msstd_process_environment_is_set("NO_COLOR") {
		win := msstd_system_is_windows()
		colorterm := env_text("COLORTERM", win)
		colors = color_depth(win, env_text("TERM", win) or "", colorterm)
	}

	return NativeTerminalCapabilities(
		input_is_terminal: in_tty, output_is_terminal: out_tty,
		error_is_terminal: err_tty, raw_mode: raw, resize_events: raw, colors: colors
	)
}

// The next bytes typed on the terminal, null when a quick read found none.
export fn msstd_terminal_raw_terminal_read_bytes(
	handle &NativeRawTerminal, quick Bool
) Bytes?! {
	raw := ms_terminal_read_bytes(handle.raw, quick)?
	if raw == null { return ok(null) }

	return ok(msrt_bytes_adopt(raw.ptr, raw.len, raw.cap))
}
