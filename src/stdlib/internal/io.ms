// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	CInt from "@std/c.ms",

	msstd_process_environment_is_set,
	msstd_process_environment_map from "@std/internal/env.ms",
	invalid_input from "@std/internal/errors.ms",
	msstd_system_os, msstd_uv_fail from "@std/internal/system.ms",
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
	columns, rows Int
}

extern fn msstd_terminal_tty_bits() Int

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

export fn msstd_terminal_capabilities() NativeTerminalCapabilities {
	bits := msstd_terminal_tty_bits()
	in_tty := (bits & 1) != 0
	out_tty := (bits & 2) != 0
	err_tty := (bits & 4) != 0
	raw := in_tty and out_tty
	var colors = 0

	if out_tty and not msstd_process_environment_is_set("NO_COLOR") {
		win := msstd_system_os() == 2
		var term String? = null
		var colorterm String? = null
		env := msstd_process_environment_map()

		if env.is_ok() {
			for entry in env.get() {
				key := if win { entry.key.upper() } else { entry.key.clone() }
				if key == "TERM" { term = entry.value.clone() }
				if key == "COLORTERM" { colorterm = entry.value.clone() }
			}
		}

		has_colorterm := colorterm != null
		t := term or ""
		ct := colorterm or ""

		if t != "dumb" {
			if win {
				colors = if not has_colorterm and t.contains("256color") {
					256
				} else {
					16777216
				}
			} else if ct == "truecolor" or ct == "24bit" {
				colors = 16777216
			} else if t.contains("256color") {
				colors = 256
			} else {
				colors = 16
			}
		}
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

export extern fn msstd_terminal_raw_terminal_read_bytes(
	handle NativeRawTerminal, quick Bool
) Bytes?!

export extern fn msstd_terminal_raw_terminal_set_restore(
	handle NativeRawTerminal, text String
) Void

export extern fn msstd_terminal_raw_terminal_size(
	handle NativeRawTerminal
) NativeTerminalSize!

export extern fn msstd_terminal_raw_terminal_write(
	handle NativeRawTerminal, text String
) Void!
