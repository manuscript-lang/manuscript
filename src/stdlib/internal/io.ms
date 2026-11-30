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

export extern fn msstd_io_redirect_null(which Int) Void!

export extern fn msstd_io_stdout_status(flush Bool) Void!

export extern fn msstd_terminal_raw_mode() NativeRawTerminal!

export extern fn msstd_terminal_capabilities() NativeTerminalCapabilities

export extern fn msstd_terminal_size() NativeTerminalSize!

export extern fn msstd_terminal_raw_terminal_close(handle NativeRawTerminal) Void

export extern fn msstd_terminal_raw_terminal_share(
	handle NativeRawTerminal
) NativeRawTerminal

export extern fn msstd_terminal_raw_terminal_read(
	handle NativeRawTerminal,
	quick Bool,
) String?!

export extern fn msstd_terminal_raw_terminal_set_restore(
	handle NativeRawTerminal,
	text String,
) Void

export extern fn msstd_terminal_raw_terminal_size(
	handle NativeRawTerminal
) NativeTerminalSize!

export extern fn msstd_terminal_raw_terminal_write(
	handle NativeRawTerminal,
	text String,
) Void!
