// ms: allow_effect ffi

import (
	CErrno, CInt, CSize, CUInt, ConstPtr, Ptr, c_memory, list_ptr from "@std/c.ms",

	msstd_uv_fail from "@std/internal/process/system.ms",
)

// The process identity and group calls, straight from libc. An error code is the
// negated `errno`, as libuv reports it.

extern fn getuid() CUInt

extern fn getgid() CUInt

extern fn geteuid() CUInt

extern fn getegid() CUInt

extern fn setuid(id CUInt) CErrno[CInt]

extern fn setgid(id CUInt) CErrno[CInt]

extern fn seteuid(id CUInt) CErrno[CInt]

extern fn setegid(id CUInt) CErrno[CInt]

extern fn getgroups(size CInt, list Ptr[CUInt]?) CErrno[CInt]

extern fn setgroups(count CSize, list ConstPtr[CUInt]) CErrno[CInt]

// The user id (0), group id (1), effective user id (2) or effective group id (3).
export fn sys_identity(which Int) UInt? {
	if which == 0 { return getuid().to_uint64() }
	if which == 1 { return getgid().to_uint64() }
	if which == 2 { return geteuid().to_uint64() }

	return getegid().to_uint64()
}

// Sets the identity `which` (numbered as `sys_identity` does) to `id`.
export fn sys_set_identity(which Int, id UInt32) Void! {
	var done CErrno[CInt] = if which == 0 {
		setuid(id)
	} else if which == 1 {
		setgid(id)
	} else if which == 2 {
		seteuid(id)
	} else {
		setegid(id)
	}
	if done.value != 0 {
		return msstd_uv_fail(-done.code.to_int(), "set identity", "")
	}
}

// The supplementary group ids of the process.
export fn sys_groups() List[UInt]! {
	var out List[UInt] = []
	total := getgroups(0, null)
	if total.value < 0 { msstd_uv_fail(-total.code.to_int(), "getgroups", "")? }
	if total.value == 0 { return ok(out) }

	mem := c_memory[CUInt](total.value.to_int().to_uint64() or 0)?
	got := getgroups(total.value, mem.pointer())
	if got.value < 0 { msstd_uv_fail(-got.code.to_int(), "getgroups", "")? }
	for i in 0..got.value.to_int() {
		out.append(mem.get(i.to_uint64() or 0).to_uint64())
	}
	return ok(out)
}

// Makes `groups` the supplementary group ids of the process.
export fn sys_set_groups(groups &List[UInt]) Void! {
	var ids = groups.map(g => g.to_uint32() or 0)
	done := setgroups(ids.length(), list_ptr(ids).as_const())
	if done.value != 0 { return msstd_uv_fail(-done.code.to_int(), "setgroups", "") }
}
