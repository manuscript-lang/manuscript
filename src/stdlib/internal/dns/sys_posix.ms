// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",

	ms_fs_read_whole from "@std/internal/abi/fs.ms",
)

export fn dns_host_config_text() Bytes {
	raw := ms_fs_read_whole("/etc/resolv.conf", null)
	if raw.is_error() { return Bytes() }

	return raw.get()
}
