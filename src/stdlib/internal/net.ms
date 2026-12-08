import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	Cidr, IpAddress from "@std/net/ip.ms",
	Datagram from "@std/net/net.ms",
	Duration from "@std/time.ms",
)

export extern type NativeConnection

export extern type NativeDatagramSocket

export extern type NativeListener

// ms: clonable
export extern type NativeNetwork

export extern fn msstd_net_ip_new(raw Bytes) IpAddress

export extern fn msstd_net_cidr_new(raw Bytes) Cidr

export extern fn msstd_net_ip_bytes(obj IpAddress) Bytes

export extern fn msstd_net_cidr_bytes(obj Cidr) Bytes

export extern fn msstd_net_network() NativeNetwork

export extern fn msstd_net_connection_share(handle NativeConnection) NativeConnection

export extern fn msstd_net_connection_alias(handle NativeConnection) NativeConnection

export extern fn msstd_net_connection_close(handle NativeConnection) Void

export extern fn msstd_net_connection_is_closed(handle NativeConnection) Bool

export extern fn msstd_net_connection_close_if_last(handle NativeConnection) Void

export extern fn msstd_net_connection_local_address(handle NativeConnection) String

export extern fn msstd_net_connection_peer_address(handle NativeConnection) String

export extern fn msstd_net_connection_read(
	handle NativeConnection,
	max_bytes Int?,
	timeout Duration?,
) Bytes?!

export extern fn msstd_net_connection_shutdown_write(handle NativeConnection) Void!

export extern fn msstd_net_connection_write_bytes(
	handle NativeConnection,
	data Bytes,
	timeout Duration?,
) Void!

export extern fn msstd_net_datagram_address(handle NativeDatagramSocket) String

export extern fn msstd_net_datagram_share(
	handle NativeDatagramSocket
) NativeDatagramSocket

export extern fn msstd_net_datagram_close(handle NativeDatagramSocket) Void

export extern fn msstd_net_datagram_close_if_last(handle NativeDatagramSocket) Void

export extern fn msstd_net_datagram_receive(
	handle NativeDatagramSocket,
	max_bytes Int?,
	timeout Duration?,
) Datagram!

export extern fn msstd_net_datagram_send_ip(
	handle NativeDatagramSocket,
	data Bytes,
	ip String,
	port Int,
	is_v6 Bool,
	timeout Duration?,
) Void!

export extern fn msstd_net_listen_ip(
	ip String,
	port Int,
	is_v6,
	any_host Bool,
) NativeListener!

export extern fn msstd_net_listener_accept(
	handle NativeListener,
	timeout Duration?,
) NativeConnection!

// Another handle on the same listener, for a promise that accepts on it; dropping it
// leaves the listener open.
export extern fn msstd_net_listener_share(handle NativeListener) NativeListener

// Waits for the next connection and returns its socket handle without wrapping it, for
// `msstd_net_connection_adopt` on any thread. A TLS listener fails.
export extern fn msstd_net_listener_accept_raw(
	handle NativeListener,
	timeout Duration?,
) Int!

// Closes a socket handle `accept_raw` returned that was never adopted.
export extern fn msstd_net_pending_release(raw Int) Void

// Wraps a socket handle `accept_raw` returned as a connection owned by the calling
// thread.
export extern fn msstd_net_connection_adopt(raw Int) NativeConnection!

export extern fn msstd_net_listener_address(handle NativeListener) String

export extern fn msstd_net_listener_close(handle NativeListener) Void

export extern fn msstd_net_network_close(net NativeNetwork) Void

export extern fn msstd_net_network_is_open(net NativeNetwork) Bool

export extern fn msstd_net_network_is_restricted(net NativeNetwork) Bool

export extern fn msstd_net_network_allow_listen(net NativeNetwork) Bool

export extern fn msstd_net_network_resolver(net NativeNetwork) String

export extern fn msstd_net_network_allows_host(
	net NativeNetwork,
	folded_host String,
	is_ip,
	ip_v6 Bool,
	ip_bytes Bytes,
) Bool

export extern fn msstd_net_network_allows_ip(
	net NativeNetwork,
	ip_v6 Bool,
	ip_bytes Bytes,
) Bool

export extern fn msstd_net_network_restrict(
	net NativeNetwork,
	folded_hosts List[String],
	packed_cidrs Bytes,
	allow_listen Bool,
) NativeNetwork!

export extern fn msstd_net_network_with_resolver(
	net NativeNetwork,
	address String,
) NativeNetwork!

export extern fn msstd_net_network_dial(
	net NativeNetwork,
	target String,
	port Int,
	timeout Duration?,
) NativeConnection!

export extern fn msstd_net_network_bind_listener(
	net NativeNetwork,
	target String,
	port Int,
	flags UInt8,
) NativeListener!

export extern fn msstd_net_network_bind_dgram(
	net NativeNetwork,
	target String,
	port Int,
	flags UInt8,
) NativeDatagramSocket!

export extern fn msstd_net_network_lookup_sys(
	net NativeNetwork,
	name String,
	family Int,
	max_records Int?,
	timeout Duration?,
) List[String]!

export extern fn msstd_net_tls_upgrade(
	handle NativeConnection,
	ctx Ptr[Void],
	server_name String,
	consume_old Bool,
	timeout Duration?,
) NativeConnection!
