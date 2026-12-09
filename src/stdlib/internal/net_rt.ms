import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Duration from "@std/time.ms",

	invalid_input, permission_denied, resource_closed from "@std/internal/errors.ms",
	NativeConnection,
	NativeDatagramSocket,
	NativeListener,
	NativeNetwork,
	msstd_net_datagram_send_ip,
	msstd_net_listen_ip,
	msstd_net_network_allow_listen,
	msstd_net_network_allows_host,
	msstd_net_network_allows_ip,
	msstd_net_network_bind_dgram,
	msstd_net_network_bind_listener,
	msstd_net_network_dial,
	msstd_net_network_is_open,
	msstd_net_network_is_restricted,
	msstd_net_network_lookup_sys,
	msstd_net_network_restrict,
	msstd_net_network_with_resolver from "@std/internal/net.ms",
	HostPort,
	ParsedIp,
	cidr_parse,
	fold_host,
	ip_normalize,
	ip_parse,
	ip_text,
	pack_addr_bytes,
	pad_ip16,
	parse_port,
	split_host_port from "@std/internal/net_ip.ms",
)

export fn net_allows_host(net NativeNetwork, host String) Bool {
	folded := fold_host(host)
	parsed := ip_parse(folded.view_bytes())

	if parsed != null {
		norm := ip_normalize(parsed)
		return msstd_net_network_allows_host(net, folded, true, norm.v6, pad_ip16(norm))
	}

	return msstd_net_network_allows_host(net, folded, false, false, Bytes())
}

export fn net_allows_ip(net NativeNetwork, ip ParsedIp) Bool {
	norm := ip_normalize(ip)
	return msstd_net_network_allows_ip(net, norm.v6, pad_ip16(norm))
}

export fn net_allows_ip_str(net NativeNetwork, ip String) Bool {
	parsed := ip_parse(ip.view_bytes())
	if parsed == null { return false }

	return net_allows_ip(net, parsed)
}

export fn net_datagram_send(
	handle NativeDatagramSocket, data Bytes, address String, timeout Duration?
) Void! {
	hp := split_host_port(address)
	if hp == null or hp.host.is_empty() { return error(invalid_input()) }

	ip := ip_parse(hp.host.view_bytes())
	port := parse_port(hp.port)
	if ip == null or port == null { return error(invalid_input()) }

	return msstd_net_datagram_send_ip(handle, data, ip_text(ip), port, ip.v6, timeout)
}

export fn net_connect(
	net NativeNetwork, address String, timeout Duration?
) NativeConnection! {
	if not msstd_net_network_is_open(net) { return error(resource_closed()) }

	hp := split_host_port(address)
	if hp != null and not net_allows_host(net, hp.host) {
		return error(permission_denied())
	}
	if hp == null or hp.host.is_empty() or hp.host.view_bytes().index_of_byte(
		0
	) != null {
		return error(invalid_input())
	}

	port := parse_port(hp.port)
	if port == null { return error(invalid_input()) }

	return msstd_net_network_dial(net, hp.host, port, timeout)
}

export fn net_connect_unix(
	net NativeNetwork, path String, timeout Duration?
) NativeConnection! {
	return msstd_net_network_dial(net, path, -1, timeout)
}

type BindSpec {
	ip String
	port Int
	v6, any_host Bool
}

// The bind target on a restricted network: only an allowed, named address listens.
fn restricted_bind(net NativeNetwork, hp HostPort, port Int?) BindSpec! {
	if not msstd_net_network_allow_listen(net) or hp.host.is_empty() or port == null {
		return error(permission_denied())
	}

	ip := ip_parse(hp.host.view_bytes())
	if ip == null or not net_allows_ip(net, ip) { return error(permission_denied()) }

	return ok(BindSpec(ip: ip_text(ip), port: port, v6: ip.v6, any_host: false))
}

// The bind target on an unrestricted network: an empty host listens on every address.
fn open_bind(hp HostPort, port Int?) BindSpec! {
	if port == null { return error(invalid_input()) }
	if hp.host.is_empty() {
		return ok(BindSpec(ip: "::", port: port, v6: true, any_host: true))
	}

	ip := ip_parse(hp.host.view_bytes())
	if ip == null { return error(invalid_input()) }

	return ok(BindSpec(ip: ip_text(ip), port: port, v6: ip.v6, any_host: false))
}

fn parse_bind_target(net NativeNetwork, address String) BindSpec! {
	if not msstd_net_network_is_open(net) { return error(resource_closed()) }

	hp := split_host_port(address)
	restricted := msstd_net_network_is_restricted(net)

	if hp == null {
		if restricted { return error(permission_denied()) }
		return error(invalid_input())
	}

	port := parse_port(hp.port)
	if restricted { return restricted_bind(net, hp, port) }

	return open_bind(hp, port)
}

fn bind_flags(v6, any_host, datagram Bool) UInt8 {
	val := (
		(if v6 { 1 } else { 0 }) + (if any_host { 2 } else { 0 })
		+ (if datagram { 4 } else { 0 })
	)
	return val.to_uint8() or 0
}

export fn net_listen(net NativeNetwork, address String) NativeListener! {
	spec := parse_bind_target(net, address)?
	return msstd_net_network_bind_listener(
		net, spec.ip, spec.port, bind_flags(spec.v6, spec.any_host, false)
	)
}

export fn net_bind_datagram(net NativeNetwork, address String) NativeDatagramSocket! {
	spec := parse_bind_target(net, address)?
	return msstd_net_network_bind_dgram(
		net, spec.ip, spec.port, bind_flags(spec.v6, spec.any_host, true)
	)
}

export fn net_listen_unix(net NativeNetwork, path String) NativeListener! {
	return msstd_net_network_bind_listener(net, path, -1, 0)
}

export fn net_listen_plain(address String) NativeListener! {
	hp := split_host_port(address)
	if hp == null { return error(invalid_input()) }

	port := parse_port(hp.port)
	if port == null { return error(invalid_input()) }
	if hp.host.is_empty() { return msstd_net_listen_ip("::", port, true, true) }

	ip := ip_parse(hp.host.view_bytes())
	if ip == null { return error(invalid_input()) }

	return msstd_net_listen_ip(ip_text(ip), port, ip.v6, false)
}

export fn net_lookup_family(
	net NativeNetwork, name String, family Int, max_records Int?, timeout Duration?
) List[String]! {
	if not msstd_net_network_is_open(net) { return error(resource_closed()) }
	if (
		name.is_empty() or name.view_bytes().index_of_byte(0) != null
		or (max_records != null and max_records < 0)
	) {
		return error(invalid_input())
	}
	if not net_allows_host(net, name) { return error(permission_denied()) }

	return msstd_net_network_lookup_sys(net, name, family, max_records, timeout)
}

export fn net_lookup(
	net NativeNetwork, name String, max_records Int?, timeout Duration?
) List[String]! {
	return net_lookup_family(net, name, 0, max_records, timeout)
}

export fn net_restrict(
	net NativeNetwork, hosts, cidrs List[String], allow_listen Bool
) NativeNetwork! {
	if not msstd_net_network_is_open(net) { return error(resource_closed()) }

	folded := hosts.map(h => fold_host(h))
	var packed = BytesBuilder()

	for item in cidrs {
		parsed := cidr_parse(item.view_bytes())
		if parsed == null { return error(invalid_input()) }

		packed.append_bytes(
			pack_addr_bytes(parsed.addr.v6, parsed.bits, parsed.addr.bytes)
		)
	}

	return msstd_net_network_restrict(net, folded, packed.build(), allow_listen)
}

export fn net_with_resolver(net NativeNetwork, address String) NativeNetwork! {
	if not msstd_net_network_is_open(net) { return error(resource_closed()) }

	hp := split_host_port(address)
	if hp == null { return error(invalid_input()) }

	ip := ip_parse(hp.host.view_bytes())
	port := parse_port(hp.port)
	if ip == null or port == null { return error(invalid_input()) }
	if not net_allows_host(net, hp.host) or not net_allows_ip(net, ip) {
		return error(permission_denied())
	}

	return msstd_net_network_with_resolver(net, address)
}
