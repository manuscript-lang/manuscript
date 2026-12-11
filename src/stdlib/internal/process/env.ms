// ms: allow_effect ffi

import (
	CChar, CInt, CSize, ConstPtr, Ptr, c_memory, c_str, pointer_to from "@std/c.ms",

	text_from_c from "@std/internal/c/text.ms",
	decode_utf8_or_enotsup,
	msstd_uv_fail,
	msstd_uv_is_err from "@std/internal/process/system.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
)

extern fn uv_cwd(buf Ptr[UInt8], size Ptr[CSize]) CInt

extern fn uv_chdir(dir ConstPtr[CChar]) CInt

extern fn uv_os_getenv(name ConstPtr[CChar], buf Ptr[UInt8], size Ptr[CSize]) CInt

extern fn uv_os_setenv(name, val ConstPtr[CChar]) CInt

extern fn uv_os_unsetenv(name ConstPtr[CChar]) CInt

extern fn ms_path_from_os(buf Ptr[UInt8], size CSize) Void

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

// libuv's `uv_env_item_t`.
extern type UvEnvItem {
	name, value ConstPtr[CChar]?
}

extern fn uv_os_environ(items Ptr[Ptr[UvEnvItem]?], count Ptr[CInt]) CInt

extern fn uv_os_free_environ(items Ptr[UvEnvItem], count CInt) Void

// The environment as a map; entries whose name or value is not UTF-8 are left out.
// ms: allow_effect ffi
export fn msstd_process_environment_map() Map[String, String]! {
	var items Ptr[UvEnvItem]? = null
	var count CInt = 0
	rc := uv_os_environ(pointer_to(items), pointer_to(count))
	if rc != 0 { msstd_uv_fail(rc.to_int(), "environ", "")? }

	found := items
	var out = Map[String, String]()
	if found == null { return ok(out) }

	rows := found.as_const().copy(count.to_int().to_uint64() or 0)

	for row in rows {
		name := row.name
		value := row.value
		if name == null or value == null { continue }

		n := name.decode_utf8()
		v := value.decode_utf8()
		if n != null and v != null { out.add(n, v) }
	}

	uv_os_free_environ(found, count)
	return ok(out)
}

export fn msstd_process_change_directory(path &String) Void! {
	if path.is_empty() or path.contains("\u{0}") {
		return error(invalid_input())
	}

	c := c_str(path)?
	return msstd_uv_fail(uv_chdir(c.pointer()).to_int(), "chdir", path)
}

export fn msstd_process_environment_is_set(name &String) Bool {
	if name.contains("=") or name.contains("\u{0}") { return false }

	if cname := c_str(name) {
		if buf := c_memory[UInt8](1024) {
			var sz CSize = 1024
			rc := uv_os_getenv(cname.pointer(), buf.pointer(), pointer_to(sz))
			return rc == 0 or msstd_uv_is_err(rc, "ENOBUFS")
		}
	}

	return false
}

export fn msstd_process_set_environment(name &String, value &String?) Void! {
	if name.is_empty() or name.contains("\u{0}") or name.contains("=") {
		return error(invalid_input())
	}

	cname := c_str(name)?

	if value != null {
		if value.contains("\u{0}") {
			return error(invalid_input())
		}

		cval := c_str(value)?
		return msstd_uv_fail(
			uv_os_setenv(cname.pointer(), cval.pointer()).to_int(), "setenv", name
		)
	}

	return msstd_uv_fail(uv_os_unsetenv(cname.pointer()).to_int(), "setenv", name)
}

export fn msstd_process_working_directory() String! {
	var sz CSize = 1024
	var buf = c_memory[UInt8](1024)?
	var rc = uv_cwd(buf.pointer(), pointer_to(sz))

	if msstd_uv_is_err(rc, "ENOBUFS") {
		var cap UInt = 2048
		if sz > 1024 { cap = sz }
		buf = c_memory[UInt8](cap)?
		sz = cap
		rc = uv_cwd(buf.pointer(), pointer_to(sz))
	}

	msstd_uv_fail(rc.to_int(), "getwd", "")?
	ms_path_from_os(buf.pointer(), sz)

	raw := buf.to_bytes().slice(0, sz)?
	return decode_utf8_or_enotsup(raw)
}
