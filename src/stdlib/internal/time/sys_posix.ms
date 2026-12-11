// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	CChar, CSSize, CSize, ConstPtr, Ptr, bytes_ptr, pointer_to from "@std/c.ms",
	CLOCK_REALTIME, Timespec, clock_gettime from "@std/c/posix.ms",
	Timestamp from "@std/time.ms",

	c_read_file, memory_prefix, scratch from "@std/internal/c/bytes.ms",
	count_of, to_csize from "@std/internal/c/int.ms",
)

extern fn getenv(name ConstPtr[UInt8]) ConstPtr[CChar]?

extern fn readlink(path ConstPtr[UInt8], buf Ptr[UInt8], bufsiz CSize) CSSize

// Current UTC wall clock time via POSIX clock_gettime.
export fn sys_wall_clock_now() Timestamp {
	var ts = Timespec(sec: 0, nsec: 0)
	void clock_gettime(CLOCK_REALTIME, pointer_to(ts))
	return Timestamp(seconds: ts.sec, nanos: ts.nsec)
}

// Raw bytes of the `TZ` environment variable, or null when unset.
export fn sys_env_tz() Bytes? {
	raw := getenv(bytes_ptr("TZ\u{0000}".view_bytes()))
	if raw == null { return null }

	return raw.to_bytes()
}

// Raw symlink target of `/etc/localtime`, or null if missing/unreadable.
export fn sys_localtime_link() Bytes? {
	buf := scratch(4096)
	n := readlink(
		bytes_ptr("/etc/localtime\u{0000}".view_bytes()), buf.pointer(), to_csize(4095)
	).to_int()
	if n <= 0 { return null }

	return memory_prefix(buf, count_of(n))
}

// Windows registry timezone key name (empty on POSIX).
export fn sys_windows_zone() String {
	return ""
}

// Contents of `/etc/localtime`, or empty `Bytes` on missing/unreadable files.
export fn sys_localtime_file() Bytes {
	return c_read_file("/etc/localtime")
}
