// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",

	c_read_file from "@std/internal/c/bytes.ms",
)

export fn dns_host_config_text() Bytes {
	return c_read_file("/etc/resolv.conf")
}
