import (
	Bytes from "@std/bytes.ms",
	CInt, Ptr, c_memory, list_ptr from "@std/c.ms",
	Cidr, IpAddress from "@std/net/ip.ms",
	Datagram from "@std/net/net.ms",
	Duration from "@std/time.ms",

	msrt_bytes_buffer, msrt_list_into_bytes from "@std/internal/c/bytes.ms",
	text_from_c from "@std/internal/c/text.ms",
	TlsCtx from "@std/internal/tls/openssl.ms",
)

// A socket handle: one native type for a connection, a datagram socket and a listener,
// so each handle operation (`msstd_net_handle_*`) is one native.
export extern type NativeHandle

export extern type NativeNetwork

export extern fn msstd_net_ip_new(raw Bytes) IpAddress

export extern fn msstd_net_cidr_new(raw Bytes) Cidr

// Copies the 18 raw bytes of an address or a CIDR into `buf`.
extern fn ms_net_ip_raw(obj IpAddress, buf Ptr[UInt8]) Void

extern fn ms_net_cidr_raw(obj Cidr, buf Ptr[UInt8]) Void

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

export extern fn msstd_net_network() NativeNetwork

// Another handle to the same network; the network lives until its last handle is
// released.
export extern fn msstd_net_network_share(net NativeNetwork) NativeNetwork

export extern fn msstd_net_handle_share(handle NativeHandle) NativeHandle

// Another handle on the same socket that does not count as an end: dropping it leaves
// the socket open.
export extern fn msstd_net_handle_alias(handle NativeHandle) NativeHandle

export extern fn msstd_net_handle_close(handle NativeHandle) Void

export extern fn msstd_net_handle_close_if_last(handle NativeHandle) Void

// Copies the handle's local (`which` 0) or peer (1) address text into `buf` and returns
// its length. Plain C ABI: C fills the buffer, Manuscript builds the `String`.
extern fn ms_net_handle_text(
	handle NativeHandle, which CInt, buf Ptr[UInt8], cap UInt
) UInt

// ms: allow_effect ffi
export fn net_handle_address(handle &NativeHandle) String {
	return text_from_c(
		(buf) => ms_net_handle_text(handle, 0, buf.pointer(), buf.length())
	)
}

export extern fn msstd_net_connection_is_closed(handle NativeHandle) Bool

// ms: allow_effect ffi
export fn net_connection_peer_address(handle &NativeHandle) String {
	return text_from_c(
		(buf) => ms_net_handle_text(handle, 1, buf.pointer(), buf.length())
	)
}

// Reads at most `cap` bytes into `dst`; `null` is the end of the stream. A plain C ABI
// call: Manuscript allocates the buffer and builds the `Bytes`.
extern fn ms_net_read_into(
	handle NativeHandle, timeout Duration?, dst Ptr[UInt8], cap UInt
) UInt?!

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

export extern fn msstd_net_connection_shutdown_write(handle NativeHandle) Void!

export extern fn msstd_net_connection_write_bytes(
	handle NativeHandle, data Bytes, timeout Duration?
) Void!

export extern fn msstd_net_datagram_receive(
	handle NativeHandle, max_bytes UInt?, timeout Duration?
) Datagram!

export extern fn msstd_net_datagram_send_ip(
	handle NativeHandle, data Bytes, ip String, port Int, is_v6 Bool, timeout Duration?
) Void!

export extern fn msstd_net_listen_ip(
	ip String, port Int, is_v6, any_host Bool
) NativeHandle!

export extern fn msstd_net_listener_accept(
	handle NativeHandle, timeout Duration?
) NativeHandle!

// Another handle on the same listener, for a promise that accepts on it; dropping it
// leaves the listener open.
// Waits for the next connection and returns its socket handle without wrapping it, for
// `msstd_net_connection_adopt` on any thread. A TLS listener fails.
export extern fn msstd_net_listener_accept_raw(
	handle NativeHandle, timeout Duration?
) Int!

// Closes a socket handle `accept_raw` returned that was never adopted.
export extern fn msstd_net_pending_release(raw Int) Void

// Wraps a socket handle `accept_raw` returned as a connection owned by the calling
// thread.
export extern fn msstd_net_connection_adopt(raw Int) NativeHandle!

export extern fn msstd_net_network_close(net NativeNetwork) Void

// A flag of the network: `which` is NETWORK_OPEN, NETWORK_RESTRICTED or
// NETWORK_ALLOW_LISTEN.
extern fn msstd_net_network_flag(net NativeNetwork, which Int) Bool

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

// Copies the network's resolver text into `buf` and returns its length.
extern fn ms_net_network_resolver_text(net NativeNetwork, buf Ptr[UInt8], cap UInt) UInt

// ms: allow_effect ffi
export fn net_network_resolver(net &NativeNetwork) String {
	return text_from_c(
		(buf) => ms_net_network_resolver_text(net, buf.pointer(), buf.length())
	)
}

export extern fn msstd_net_network_allows_host(
	net NativeNetwork, folded_host String, is_ip, ip_v6 Bool, ip_bytes Bytes
) Bool

export extern fn msstd_net_network_allows_ip(
	net NativeNetwork, ip_v6 Bool, ip_bytes Bytes
) Bool

export extern fn msstd_net_network_restrict(
	net NativeNetwork, folded_hosts List[String], packed_cidrs Bytes, allow_listen Bool
) NativeNetwork!

export extern fn msstd_net_network_with_resolver(
	net NativeNetwork, address String
) NativeNetwork!

export extern fn msstd_net_network_dial(
	net NativeNetwork, target String, port Int, timeout Duration?
) NativeHandle!

// Binds a listener or, with the datagram bit of `flags`, a datagram socket.
export extern fn msstd_net_network_bind(
	net NativeNetwork, target String, port Int, flags UInt8
) NativeHandle!

export extern fn msstd_net_network_lookup_sys(
	net NativeNetwork, name String, family Int, max_records UInt?, timeout Duration?
) List[String]!

export extern fn msstd_net_tls_upgrade(
	handle NativeHandle, ctx Ptr[TlsCtx], server_name String, consume_old Bool,
	timeout Duration?
) NativeHandle!
