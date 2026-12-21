// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	pointer_to from "@std/c.ms",
	Timestamp from "@std/time.ms",

	PATH_READLINK, ms_fs_path_resolve, ms_fs_read_whole from "@std/internal/abi/fs.ms",
	ms_os_env_bytes, ms_os_wall_clock from "@std/internal/abi/process.ms",
)

// Current UTC wall clock time.
export fn sys_wall_clock_now() Timestamp {
	var sec = 0
	var nsec = 0
	ms_os_wall_clock(pointer_to(sec), pointer_to(nsec))
	return Timestamp(seconds: sec, nanos: nsec)
}

// Raw bytes of the `TZ` environment variable, or null when unset.
export fn sys_env_tz() Bytes? {
	raw := ms_os_env_bytes("TZ")
	if raw.is_error() { return null }

	return raw.get()
}

// Raw symlink target of `/etc/localtime`, or null if missing/unreadable.
export fn sys_localtime_link() Bytes? {
	raw := ms_fs_path_resolve("/etc/localtime".view_bytes(), PATH_READLINK)
	if raw.is_error() { return null }

	return raw.get()
}

// Windows registry timezone key name (empty on POSIX).
export fn sys_windows_zone() String {
	return ""
}

// Contents of `/etc/localtime`, or empty `Bytes` on missing/unreadable files.
export fn sys_localtime_file() Bytes {
	raw := ms_fs_read_whole("/etc/localtime", null)
	if raw.is_error() { return Bytes() }

	return raw.get()
}
