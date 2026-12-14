import (
	Bytes from "@std/bytes.ms",
	Duration from "@std/time.ms",

	msstd_net_bind, msstd_net_datagram_send_ip, msstd_net_dial,
	msstd_net_lookup_sys from "@std/internal/abi/net.ms",
	HostPort, ip_parse, ip_text, parse_port,
	split_host_port from "@std/internal/net/ip.ms",
	NativeHandle from "@std/internal/net/net.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
)

export fn net_datagram_send(
	handle &NativeHandle, data &Bytes, address &String, timeout &Duration?
) Void! {
	hp := split_host_port(address)
	if hp == null or hp.host.is_empty() { return error(invalid_input()) }

	ip := ip_parse(hp.host.view_bytes())
	port := parse_port(hp.port)
	if ip == null or port == null { return error(invalid_input()) }

	return msstd_net_datagram_send_ip(
		handle.raw, data, ip_text(ip), port, ip.v6, timeout
	)
}

export fn net_connect(address &String, timeout &Duration?) NativeHandle! {
	hp := split_host_port(address)
	if hp == null or hp.host.is_empty() or hp.host.view_bytes().index_of_byte(
		0
	) != null {
		return error(invalid_input())
	}

	port := parse_port(hp.port)
	if port == null { return error(invalid_input()) }

	return ok(NativeHandle(raw: msstd_net_dial(hp.host, port, timeout)?))
}

export fn net_connect_unix(path &String, timeout &Duration?) NativeHandle! {
	return ok(NativeHandle(raw: msstd_net_dial(path, -1, timeout)?))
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

fn parse_bind_target(address &String) BindSpec! {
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
	return val.to_uint8_wrapping()
}

export fn net_listen(address &String) NativeHandle! {
	spec := parse_bind_target(address)?
	return ok(NativeHandle(
		raw: msstd_net_bind(
			spec.ip, spec.port, bind_flags(spec.v6, spec.any_host, false)
		)?
	))
}

export fn net_bind_datagram(address &String) NativeHandle! {
	spec := parse_bind_target(address)?
	return ok(NativeHandle(
		raw: msstd_net_bind(
			spec.ip, spec.port, bind_flags(spec.v6, spec.any_host, true)
		)?
	))
}

export fn net_listen_unix(path &String) NativeHandle! {
	return ok(NativeHandle(raw: msstd_net_bind(path, -1, 0)?))
}

export fn net_lookup_family(
	name &String, family Int, max_records UInt?, timeout &Duration?
) List[String]! {
	if name.is_empty() or name.view_bytes().index_of_byte(0) != null {
		return error(invalid_input())
	}
	return msstd_net_lookup_sys(name, family, max_records, timeout)
}

// Whether `address` is an IP literal with a port, the form of a DNS server address.
export fn dns_server_valid(address &String) Bool {
	hp := split_host_port(address)
	if hp == null { return false }

	return ip_parse(hp.host.view_bytes()) != null and parse_port(hp.port) != null
}
