// ms: allow_effect ffi

// The process identity and group calls, through the `ms_os_*` natives.

import (
	ms_os_groups, ms_os_identity, ms_os_set_groups, ms_os_set_identity
) from "@std/internal/abi/process.ms"

// The user id (0), group id (1), effective user id (2) or effective group id (3).
export fn sys_identity(which Int) UInt? {
	id := ms_os_identity(which)
	if id < 0 { return null }

	return id.to_uint64()
}

// Sets the identity `which` (numbered as `sys_identity` does) to `id`.
export fn sys_set_identity(which Int, id UInt32) Void! {
	return ms_os_set_identity(which, id)
}

// The supplementary group ids of the process.
export fn sys_groups() List[UInt]! {
	return ms_os_groups()
}

// Makes `groups` the supplementary group ids of the process.
export fn sys_set_groups(groups &List[UInt]) Void! {
	return ms_os_set_groups(groups)
}
