// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CLastError, CSize, ConstPtr, Ptr, list_ptr, pointer_to from "@std/c.ms",
	FileTime, GetSystemTimePreciseAsFileTime from "@std/c/win32.ms",
	bit_and, bit_or, shift_left from "@std/math/math.ms",
	Timestamp from "@std/time.ms",
)

extern fn calloc(count, size CSize) Ptr[Void]?

extern fn free(ptr Ptr[Void]) Void

extern fn SetLastError(err_code UInt32) Void

extern fn GetEnvironmentVariableW(
	name ConstPtr[UInt16],
	buf Ptr[UInt16],
	size UInt32,
) CLastError[UInt32]

extern fn GetDynamicTimeZoneInformation(out Ptr[Void]) UInt32

fn to_csize(n Int) CSize {
	return (if n > 0 { n } else { 0 }).to_uint64() or 0
}

fn floor_div(a, b Int) Int {
	q := a / b
	if a % b != 0 and (a < 0) != (b < 0) { return q - 1 }

	return q
}

fn floor_mod(a, b Int) Int {
	return a - floor_div(a, b) * b
}

// Decodes up to `max_units` UTF-16LE code units (stopping early at NUL) to UTF-8 Bytes.
fn utf16_list_to_utf8(units List[UInt16], offset, max_units Int) Bytes {
	var out = BytesBuilder()
	limit := if offset + max_units < units.length() { offset + max_units } else { units.length() }
	var i = offset

	while i < limit {
		unit := units[i].to_int()
		if unit == 0 { break }

		i += 1

		var cp = unit

		if unit >= 0xD800 and unit <= 0xDBFF {
			if i < limit {
				low := units[i].to_int()

				if low >= 0xDC00 and low <= 0xDFFF {
					i += 1
					cp = 0x10000 + shift_left(unit - 0xD800, 10) + (low - 0xDC00)
				} else {
					cp = 0xFFFD
				}
			} else {
				cp = 0xFFFD
			}
		} else if unit >= 0xDC00 and unit <= 0xDFFF {
			cp = 0xFFFD
		}

		if cp < 0x80 {
			out.append(cp.to_uint8() or 0)
		} else if cp < 0x800 {
			out.append((0xC0 + (cp / 64)).to_uint8() or 0)
			out.append((0x80 + (cp % 64)).to_uint8() or 0)
		} else if cp < 0x10000 {
			out.append((0xE0 + (cp / 4096)).to_uint8() or 0)
			out.append((0x80 + ((cp / 64) % 64)).to_uint8() or 0)
			out.append((0x80 + (cp % 64)).to_uint8() or 0)
		} else {
			out.append((0xF0 + (cp / 262144)).to_uint8() or 0)
			out.append((0x80 + ((cp / 4096) % 64)).to_uint8() or 0)
			out.append((0x80 + ((cp / 64) % 64)).to_uint8() or 0)
			out.append((0x80 + (cp % 64)).to_uint8() or 0)
		}
	}

	return out.build()
}

// Current UTC wall clock time via GetSystemTimePreciseAsFileTime.
export fn sys_wall_clock_now() Timestamp {
	var ft = FileTime(low: 0, high: 0)
	GetSystemTimePreciseAsFileTime(pointer_to(ft))

	ticks := (
		bit_or(
			shift_left(ft.high.to_int(), 32),
			bit_and(ft.low.to_int(), 0xFFFFFFFF),
		)
		- 116444736000000000
	)
	seconds := floor_div(ticks, 10000000)
	nanos := floor_mod(ticks, 10000000) * 100
	return Timestamp(seconds: seconds, nanos: nanos)
}

// Raw UTF-8 bytes of the `TZ` environment variable via GetEnvironmentVariableW, or null
// when unset.
export fn sys_env_tz() Bytes? {
	var name List[UInt16] = [84, 90, 0]
	raw := calloc(to_csize(4099), to_csize(2))
	if raw == null { return null }

	u16 Ptr[UInt16] := raw
	buf_len UInt32 := 4099
	SetLastError(0)

	res := GetEnvironmentVariableW(list_ptr(name).as_const(), u16, buf_len)
	count := res.value.to_int()
	code := res.code.to_int()

	if count == 0 {
		free(raw)
		if code == 0 { return Bytes([]) }

		return null
	}

	if count >= 4098 {
		free(raw)

		// Any value >= 4097 UTF-16 code units yields > 4096 UTF-8 bytes; mark as
		// overlong.
		var over = BytesBuilder()
		for i in 0..4097 {
			over.append(97)
		}
		return over.build()
	}

	units := u16.as_const().copy(count)
	free(raw)
	return utf16_list_to_utf8(units, 0, count)
}

// Raw symlink target of `/etc/localtime` (absent on Windows).
export fn sys_localtime_link() Bytes? {
	return null
}

// Windows TimeZoneKeyName from GetDynamicTimeZoneInformation, or empty string on
// failure.
export fn sys_windows_zone() String {
	raw := calloc(to_csize(1), to_csize(512))
	if raw == null { return "" }

	res := GetDynamicTimeZoneInformation(raw).to_int()

	if res == 4294967295 {
		free(raw)
		return ""
	}

	// DYNAMIC_TIME_ZONE_INFORMATION.TimeZoneKeyName starts at byte 172 (UInt16 index
	// 86) for 128 WCHARs.
	u16 Ptr[UInt16] := raw
	units := u16.as_const().copy(214)
	free(raw)

	bytes := utf16_list_to_utf8(units, 86, 128)
	return bytes.decode_utf8() or ""
}

// Contents of `/etc/localtime` (absent on Windows).
export fn sys_localtime_file() Bytes {
	return Bytes([])
}
