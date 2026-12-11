import (
	Bytes from "@std/bytes.ms",
	c_memory, list_ptr from "@std/c.ms",
	Cidr, IpAddress from "@std/net/ip.ms",
	Duration from "@std/time.ms",

	ms_net_cidr_raw,
	ms_net_handle_text,
	ms_net_ip_raw,
	ms_net_network_resolver_text,
	ms_net_read_into,
	msstd_net_network_flag from "@std/internal/abi/net.ms",
	msrt_bytes_buffer, msrt_list_into_bytes from "@std/internal/c/bytes.ms",
	text_from_c from "@std/internal/c/text.ms",
)

// A socket handle: one native type for a connection, a datagram socket and a listener,
// so each handle operation (`msstd_net_handle_*`) is one native.
export extern type NativeHandle

export extern type NativeNetwork

// ms: allow_effect ffi
export fn net_ip_bytes(obj &IpAddress) Bytes {
	var buf = c_memory[UInt8](18).get()
	ms_net_ip_raw(obj, buf.pointer())
	return buf.to_bytes()
}

// ms: allow_effect ffi
export fn net_cidr_bytes(obj &Cidr) Bytes {
	var buf = c_memory[UInt8](18).get()
	ms_net_cidr_raw(obj, buf.pointer())
	return buf.to_bytes()
}

// ms: allow_effect ffi
export fn net_handle_address(handle &NativeHandle) String {
	return text_from_c(
		(buf) => ms_net_handle_text(handle, 0, buf.pointer(), buf.length())
	)
}

// ms: allow_effect ffi
export fn net_connection_peer_address(handle &NativeHandle) String {
	return text_from_c(
		(buf) => ms_net_handle_text(handle, 1, buf.pointer(), buf.length())
	)
}

// The next chunk of at most `max_bytes` (64 KiB when not given), or null at the end of
// the stream.
// ms: allow_effect ffi
export fn net_connection_read(
	handle &NativeHandle, max_bytes UInt?, timeout Duration?
) Bytes?! {
	cap := max_bytes or READ_CHUNK
	var buf = msrt_bytes_buffer(if cap < READ_CHUNK { cap } else { READ_CHUNK })
	room := buf.length()
	got := ms_net_read_into(handle, timeout, list_ptr(buf), room)?
	if got == null { return ok(null) }

	buf.truncate(got)
	return ok(msrt_list_into_bytes(buf))
}

READ_CHUNK UInt := 65536
export NETWORK_OPEN Int := 0
export NETWORK_RESTRICTED Int := 1
export NETWORK_ALLOW_LISTEN Int := 2

export fn network_is_open(net &NativeNetwork) Bool {
	return msstd_net_network_flag(net, NETWORK_OPEN)
}

export fn network_is_restricted(net &NativeNetwork) Bool {
	return msstd_net_network_flag(net, NETWORK_RESTRICTED)
}

export fn network_allows_listen(net &NativeNetwork) Bool {
	return msstd_net_network_flag(net, NETWORK_ALLOW_LISTEN)
}

// ms: allow_effect ffi
export fn net_network_resolver(net &NativeNetwork) String {
	return text_from_c(
		(buf) => ms_net_network_resolver_text(net, buf.pointer(), buf.length())
	)
}
