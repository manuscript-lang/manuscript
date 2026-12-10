// ms: allow_effect ffi

import msstd_uv_fail from "@std/internal/process/system.ms"

// Windows has no user, group or supplementary-group ids: reading an identity gives
// nothing and changing one reports "not supported", as libuv names it.

ENOTSUP := -4049

export fn sys_identity(which Int) UInt? {
	return null
}

export fn sys_set_identity(which Int, id UInt32) Void! {
	return msstd_uv_fail(ENOTSUP, "set identity", "")
}

export fn sys_groups() List[UInt]! {
	msstd_uv_fail(ENOTSUP, "getgroups", "")?
	return ok([])
}

export fn sys_set_groups(groups &List[UInt]) Void! {
	return msstd_uv_fail(ENOTSUP, "setgroups", "")
}
