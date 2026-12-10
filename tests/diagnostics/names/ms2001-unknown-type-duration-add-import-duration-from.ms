// conform: tags=diagnostics
// conform: phase=check
interface DatagramSocket {
	fn address() String
	fn close() Void
	fn receive(
		max_bytes Int? = null,
		timeout &Duration? = null,
	) Datagram!
	fn send(
		data &String,
		address &String,
		timeout &Duration? = null,
	) Void!
	fn send_bytes(
		data &Bytes,
		address &String,
		timeout &Duration? = null,
	) Void!
}
// expect-error: MS2001 8:18 unknown type Duration; add: import Duration from "@std/time.ms"
// expect-fix: 1:1-1:1 "import Duration from \"@std/time.ms\"\n"
// expect-error: MS2001 9:7 unknown type Datagram; add: import Datagram from "@std/net/net.ms"
// expect-fix: 1:1-1:1 "import Datagram from \"@std/net/net.ms\"\n"
// expect-error: MS2001 13:18 unknown type Duration; add: import Duration from "@std/time.ms"
// expect-fix: 1:1-1:1 "import Duration from \"@std/time.ms\"\n"
// expect-error: MS2001 16:15 unknown type Bytes; add: import Bytes from "@std/bytes.ms"
// expect-fix: 1:1-1:1 "import Bytes from \"@std/bytes.ms\"\n"
// expect-error: MS2001 18:18 unknown type Duration; add: import Duration from "@std/time.ms"
// expect-fix: 1:1-1:1 "import Duration from \"@std/time.ms\"\n"
