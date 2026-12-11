// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr, pointer_to from "@std/c.ms",

	GetNetworkParams, WinFixedInfoHead, WinIpAddrString from "@std/internal/abi/net.ms",
	msrt_bytes_from_ptr from "@std/internal/c/bytes.ms",
	to_csize from "@std/internal/c/int.ms",
	ms_alloc, ms_free from "@std/internal/c/memory.ms",
)

ERROR_BUFFER_OVERFLOW := 111
NO_ERROR := 0

type CMemGuard {
	raw Ptr[WinFixedInfoHead]?
}

fn move CMemGuard.close() Void! {
	p := self.raw
	self.raw = null
	if p != null { ms_free(p) }
}

fn append_c_ip(var out &BytesBuilder, node &WinIpAddrString) Void {
	bytes := [
		node.b0, node.b1, node.b2, node.b3, node.b4, node.b5, node.b6, node.b7, node.b8,
		node.b9, node.b10, node.b11, node.b12, node.b13, node.b14, node.b15
	]
	out.append_bytes("nameserver ".view_bytes())

	for b in bytes {
		if b.to_int() == 0 { break }

		out.append(b)
	}

	out.append(10)
}

fn append_search_list(var out &BytesBuilder, info Ptr[WinFixedInfoHead]) Void {
	raw := msrt_bytes_from_ptr(info.as_const(), 264)

	if raw.get(132).to_int() != 0 {
		out.append_bytes("search ".view_bytes())

		var i UInt = 132

		while i < 264 {
			b := raw.get(i)
			if b.to_int() == 0 { break }

			out.append(b)
			i += 1
		}

		out.append(10)
	}
}

export fn dns_host_config_text() Bytes {
	var size UInt32 = 0
	rc0 := GetNetworkParams(null, pointer_to(size)).to_int()
	sz := size.to_uint64()
	if rc0 != ERROR_BUFFER_OVERFLOW or sz < 296 { return Bytes([]) }

	block := ms_alloc(to_csize(sz))
	info Ptr[WinFixedInfoHead] := block
	mem := CMemGuard(raw: info)
	buf := mem.raw
	if buf == null { return Bytes([]) }

	rc := GetNetworkParams(buf, pointer_to(size)).to_int()
	if rc != NO_ERROR { return Bytes([]) }

	head := buf.read()
	var out = BytesBuilder()
	append_c_ip(out, head.dns_list)

	var cur Ptr[WinIpAddrString]? = head.dns_list.next

	while cur != null {
		c := cur
		if c == null { break }

		node := c.read()
		append_c_ip(out, node)
		cur = node.next
	}

	append_search_list(out, buf)
	return out.build()
}
