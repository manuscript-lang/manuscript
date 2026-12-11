// ms: allow_effect ffi

import (
	Ptr from "@std/c.ms",

	text_from_c from "@std/internal/c/text.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
)

extern fn ms_host_cwd() String!

extern fn ms_host_chdir(path String) Void!

extern fn ms_host_env_is_set(name String) Bool

extern fn ms_host_set_env(name, value String) Void!

extern fn ms_host_unset_env(name String) Void!

extern fn ms_arg_count() UInt

extern fn ms_arg_text(index UInt, dst Ptr[UInt8], cap UInt) UInt

// The startup arguments from `first` on (0 includes the executable path), each a new
// `String`.
// ms: allow_effect ffi
fn arguments_from(first UInt) List[String] {
	var out = List[String]()
	var i = first
	count := ms_arg_count()

	while i < count {
		index := i
		out.append(
			text_from_c(
				(buf) => ms_arg_text(index, buf.pointer(), buf.length())
			)
		)
		i += 1
	}

	return out
}

export fn msrt_args() List[String] {
	return arguments_from(1)
}

export fn msrt_argv() List[String] {
	return arguments_from(0)
}

export extern fn msstd_process_environment_map() Map[String, String]!

export fn msstd_process_change_directory(path &String) Void! {
	if path.is_empty() or path.contains("\u{0}") {
		return error(invalid_input())
	}
	return ms_host_chdir(path)
}

export fn msstd_process_environment_is_set(name &String) Bool {
	if name.contains("=") or name.contains("\u{0}") { return false }
	return ms_host_env_is_set(name)
}

export fn msstd_process_set_environment(name &String, value &String?) Void! {
	if name.is_empty() or name.contains("\u{0}") or name.contains("=") {
		return error(invalid_input())
	}

	if value != null {
		if value.contains("\u{0}") {
			return error(invalid_input())
		}
		return ms_host_set_env(name, value)
	}

	return ms_host_unset_env(name)
}

export fn msstd_process_working_directory() String! {
	return ms_host_cwd()
}
