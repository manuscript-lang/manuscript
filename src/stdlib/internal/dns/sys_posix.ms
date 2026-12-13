// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",

	ms_os_read_file from "@std/internal/abi/process.ms",
)

export fn dns_host_config_text() Bytes {
	raw := ms_os_read_file("/etc/resolv.conf")
	if raw.is_error() { return Bytes() }

	return raw.get()
}
