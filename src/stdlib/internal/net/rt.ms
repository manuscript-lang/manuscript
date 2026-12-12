import (
	Bytes from "@std/bytes.ms",
	Duration from "@std/time.ms",

	msstd_net_datagram_send_ip,
	msstd_net_listen_ip,
	msstd_net_network_bind,
	msstd_net_network_dial,
	msstd_net_network_lookup_sys,
	msstd_net_network_with_resolver from "@std/internal/abi/net.ms",
	HostPort,
	ip_parse,
	ip_text,
	parse_port,
	split_host_port from "@std/internal/net/ip.ms",
	NativeHandle, NativeNetwork, network_is_open from "@std/internal/net/net.ms",
	invalid_input, resource_closed from "@std/internal/runtime/errors.ms",
)

export fn net_datagram_send(
	handle &NativeHandle, data &Bytes, address &String, timeout &Duration?
) Void! {
	hp := split_host_port(address)
	if hp == null or hp.host.is_empty() { return error(invalid_input()) }

	ip := ip_parse(hp.host.view_bytes())
	port := parse_port(hp.port)
	if ip == null or port == null { return error(invalid_input()) }

	return msstd_net_datagram_send_ip(handle, data, ip_text(ip), port, ip.v6, timeout)
}

export fn net_connect(
	net &NativeNetwork, address &String, timeout &Duration?
) NativeHandle! {
	if not network_is_open(net) { return error(resource_closed()) }

	hp := split_host_port(address)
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
	net &NativeNetwork, path &String, timeout &Duration?
) NativeHandle! {
	return msstd_net_network_dial(net, path, -1, timeout)
}

type BindSpec {
	ip String
	port Int
	v6, any_host Bool
}

// The bind target: an empty host listens on every address.
fn bind_target(hp &HostPort, port Int?) BindSpec! {
	if port == null { return error(invalid_input()) }
	if hp.host.is_empty() {
		return ok(BindSpec(ip: "::", port: port, v6: true, any_host: true))
	}

	ip := ip_parse(hp.host.view_bytes())
	if ip == null { return error(invalid_input()) }

	return ok(BindSpec(ip: ip_text(ip), port: port, v6: ip.v6, any_host: false))
}

fn parse_bind_target(net &NativeNetwork, address &String) BindSpec! {
	if not network_is_open(net) { return error(resource_closed()) }

	hp := split_host_port(address)
	if hp == null { return error(invalid_input()) }

	port := parse_port(hp.port)
	return bind_target(hp, port)
}

fn bind_flags(v6, any_host, datagram Bool) UInt8 {
	val := (
		(if v6 { 1 } else { 0 }) + (if any_host { 2 } else { 0 })
		+ (if datagram { 4 } else { 0 })
	)
	return val.to_uint8() or 0
}

export fn net_listen(net &NativeNetwork, address &String) NativeHandle! {
	spec := parse_bind_target(net, address)?
	return msstd_net_network_bind(
		net, spec.ip, spec.port, bind_flags(spec.v6, spec.any_host, false)
	)
}

export fn net_bind_datagram(net &NativeNetwork, address &String) NativeHandle! {
	spec := parse_bind_target(net, address)?
	return msstd_net_network_bind(
		net, spec.ip, spec.port, bind_flags(spec.v6, spec.any_host, true)
	)
}

export fn net_listen_unix(net &NativeNetwork, path &String) NativeHandle! {
	return msstd_net_network_bind(net, path, -1, 0)
}

export fn net_listen_plain(address &String) NativeHandle! {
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
	net &NativeNetwork, name &String, family Int, max_records UInt?, timeout &Duration?
) List[String]! {
	if not network_is_open(net) { return error(resource_closed()) }
	if name.is_empty() or name.view_bytes().index_of_byte(0) != null {
		return error(invalid_input())
	}

	return msstd_net_network_lookup_sys(net, name, family, max_records, timeout)
}

export fn net_lookup(
	net &NativeNetwork, name &String, max_records UInt?, timeout &Duration?
) List[String]! {
	return net_lookup_family(net, name, 0, max_records, timeout)
}

export fn net_with_resolver(net &NativeNetwork, address &String) NativeNetwork! {
	if not network_is_open(net) { return error(resource_closed()) }

	hp := split_host_port(address)
	if hp == null { return error(invalid_input()) }

	ip := ip_parse(hp.host.view_bytes())
	port := parse_port(hp.port)
	if ip == null or port == null { return error(invalid_input()) }

	return msstd_net_network_with_resolver(net, address)
}
