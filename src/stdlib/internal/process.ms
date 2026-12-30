// ms: allow_effect ffi

import ms_os_env_bytes, msstd_sys_platform_bits from "@std/internal/abi/process.ms"

export fn valid_env_name(name &String) Bool {
	return not name.is_empty() and not name.contains_any("=\u{0}")
}

export fn msstd_process_environment_is_set(name &String) Bool {
	if name.contains_any("=\u{0}") { return false }
	return ms_os_env_bytes(name).is_ok()
}

// The value of variable `name`, or null when it is unset or not valid UTF-8.
export fn msstd_process_env(name &String) String? {
	if not valid_env_name(name) { return null }
	if raw := ms_os_env_bytes(name) { return raw.decode_utf8() }

	return null
}

export fn msstd_system_is_windows() Bool {
	return (msstd_sys_platform_bits() & 3) == 2
}

export fn os_name_of(bits Int) String {
	return match bits & 3 {
		2 => "windows"
		1 => "darwin"
		_ => "linux"
	}
}

export fn architecture_of(bits Int) String {
	return if (bits & 4) != 0 { "arm64" } else { "amd64" }
}
