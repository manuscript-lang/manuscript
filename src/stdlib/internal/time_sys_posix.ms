// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CChar, CInt, CSSize, CSize, ConstPtr, Ptr, bytes_ptr, pointer_to from "@std/c.ms",
	CLOCK_REALTIME, Timespec, clock_gettime from "@std/c/posix.ms",
	Timestamp from "@std/time.ms",

	msrt_bytes_from_ptr from "@std/internal/c_bytes.ms",
)

extern type CFile

extern fn malloc(size CSize) Ptr[Void]?

extern fn free(ptr Ptr[Void]) Void

extern fn getenv(name ConstPtr[Void]) ConstPtr[CChar]?

extern fn readlink(path ConstPtr[Void], buf Ptr[Void], bufsiz CSize) CSSize

extern fn fopen(path, mode ConstPtr[Void]) Ptr[CFile]?

extern fn fread(ptr Ptr[Void], size, nmemb CSize, stream Ptr[CFile]) CSize

extern fn ferror(stream Ptr[CFile]) CInt

extern fn fclose(stream Ptr[CFile]) CInt

fn to_csize(n Int) CSize {
	return (if n > 0 { n } else { 0 }).to_uint64() or 0
}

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
	raw := malloc(to_csize(4096))
	if raw == null { return null }

	n UInt := readlink(bytes_ptr("/etc/localtime\u{0000}".view_bytes()), raw, to_csize(4095)).to_int()

	if n <= 0 {
		free(raw)
		return null
	}

	u8 Ptr[UInt8] := raw
	out := msrt_bytes_from_ptr(u8.as_const(), n)
	free(raw)
	return out
}

// Windows registry timezone key name (empty on POSIX).
export fn sys_windows_zone() String {
	return ""
}

// Contents of `/etc/localtime`, or empty `Bytes` on missing/unreadable files.
export fn sys_localtime_file() Bytes {
	fp := fopen(
		bytes_ptr("/etc/localtime\u{0000}".view_bytes()),
		bytes_ptr("rb\u{0000}".view_bytes()),
	)
	if fp == null { return Bytes([]) }

	raw := malloc(to_csize(4096))

	if raw == null {
		void fclose(fp)
		return Bytes([])
	}

	u8 Ptr[UInt8] := raw
	var out = BytesBuilder()
	var failed = false

	while true {
		n UInt := fread(raw, to_csize(1), to_csize(4096), fp).to_int() or 0
		if n > 0 {
			out.append_bytes(msrt_bytes_from_ptr(u8.as_const(), n))
		}

		if n < 4096 {
			if ferror(fp) != 0 { failed = true }
			break
		}
	}

	free(raw)
	void fclose(fp)
	if failed { return Bytes([]) }

	return out.build()
}
