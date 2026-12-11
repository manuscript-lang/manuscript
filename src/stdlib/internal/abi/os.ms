// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",
)

// The `ms_os_*` natives (runtime/std/os.c): wall clock, identity, groups, environment
// text, symlinks, whole-file reads and float parsing. Declared once here, so no other
// module names a libc function.
export extern fn ms_os_wall_clock(sec, nsec Ptr[Int]) Void

export extern fn ms_os_env_bytes(name String) Bytes!

export extern fn ms_os_readlink(path String) Bytes!

export extern fn ms_os_read_file(path String) Bytes!

export extern fn ms_os_parse_f64(text String) Float

export extern fn ms_os_parse_f32(text String) Float32

export extern fn ms_os_identity(which Int) Int

export extern fn ms_os_set_identity(which Int, id UInt32) Void!

export extern fn ms_os_groups() List[UInt]!

export extern fn ms_os_set_groups(ids List[UInt]) Void!
