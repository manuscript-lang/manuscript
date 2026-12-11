// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CSize, Ptr, pointer_to from "@std/c.ms",

	msrt_bytes_from_ptr from "@std/internal/c/bytes.ms",
	to_csize from "@std/internal/c/int.ms",
)

ERROR_BUFFER_OVERFLOW := 111
NO_ERROR := 0

extern type WinIpAddrString {
	next Ptr[WinIpAddrString]?
	b0, b1, b2, b3, b4, b5, b6, b7 UInt8
	b8, b9, b10, b11, b12, b13, b14, b15 UInt8
}

// Prefix of Windows FIXED_INFO ending at DnsServerList (offset 272 on 64-bit Windows):
// HostName[132] (33 UInt32) + DomainName[132] (33 UInt32) = 264 bytes + 8B
// CurrentDnsServer = 272B.
extern type WinFixedInfoHead {
	h0, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, h13, h14, h15 UInt32
	h16, h17, h18, h19, h20, h21, h22, h23, h24, h25, h26, h27, h28, h29, h30, h31, h32 UInt32
	d0, d1, d2, d3, d4, d5, d6, d7, d8, d9, d10, d11, d12, d13, d14, d15 UInt32
	d16, d17, d18, d19, d20, d21, d22, d23, d24, d25, d26, d27, d28, d29, d30, d31, d32 UInt32
	current_dns Ptr[WinIpAddrString]?
	dns_list WinIpAddrString
}

// ms: allow MSL143 malloc returns memory with no C type
extern fn malloc(size CSize) Ptr[Void]?

// ms: allow MSL143 free takes memory of any C type
extern fn free(ptr Ptr[Void]?) Void

extern fn GetNetworkParams(info Ptr[WinFixedInfoHead]?, len Ptr[UInt32]) UInt32

type CMemGuard {
	raw Ptr[WinFixedInfoHead]?
}

fn move CMemGuard.close() Void! {
	p := self.raw
	self.raw = null
	if p != null { free(p) }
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

	block := malloc(to_csize(sz))
	if block == null { return Bytes([]) }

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
