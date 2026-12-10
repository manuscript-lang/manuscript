// What the HTTP/1.x server needs to know about a header store.

import (
	header_kind, note_header, partial_raw from "@std/internal/http_h1_parse.ms",
	HeaderStore, header_store_is_text from "@std/internal/http_headers.ms",
)

export type H1Scan {
	hosts, host_off, host_len UInt
	has_close, has_keep_alive, expect_continue, has_upgrade, text Bool
}

export fn h1_scan(hdrs &HeaderStore) H1Scan {
	var res = partial_raw()
	bv := hdrs.blob.view(0, hdrs.blob.length())
	var g UInt = 0

	while g < hdrs.groups.length() / 4 {
		kind := header_kind(bv, hdrs.groups[g * 4], hdrs.groups[(g * 4) + 1])
		vfirst := hdrs.groups[(g * 4) + 2]
		var v UInt = 0

		while kind > 0 and v < hdrs.groups[(g * 4) + 3] {
			vi := (vfirst + v) * 2
			note_header(bv, kind, hdrs.vals[vi], hdrs.vals[vi + 1], res)
			v += 1
		}

		g += 1
	}

	return H1Scan(
		hosts: res.hosts, host_off: res.host_off, host_len: res.host_len,
		has_close: res.has_close, has_keep_alive: res.has_keep_alive,
		expect_continue: res.expect_continue, has_upgrade: res.has_upgrade,
		text: header_store_is_text(hdrs)
	)
}
