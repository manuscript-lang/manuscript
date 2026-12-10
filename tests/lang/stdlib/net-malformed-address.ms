// conform: tags=testing,tier-io
// conform: phase=test
import (
	Datagram, bind_datagram, connect, listen from "@std/net/net.ms",
	expect_equal, expect_error, expect_ok from "@std/test/test.ms",
)

// A missing or malformed port is invalid input (EINVAL), not an I/O failure (EIO).
fn kind_of(e &Error) String {
	return e.kind.clone() or ""
}

test "malformed host and port text returns EINVAL" {
	for address in [
		"abc", "", "127.0.0.1:", "127.0.0.1:99999", "127.0.0.1:-1", "127.0.0.1:abc",
		"::1:0"
	] {
		l := expect_error(listen(address))?
		void expect_equal(kind_of(l), "EINVAL")?

		d := expect_error(bind_datagram(address))?
		void expect_equal(kind_of(d), "EINVAL")?

		c := expect_error(connect(address).wait())?
		void expect_equal(kind_of(c), "EINVAL")?
	}

	return ok()
}

test "a datagram sent to a malformed address returns EINVAL" {
	var sock = expect_ok(bind_datagram("127.0.0.1:0"))?
	e := expect_error(sock.output.write(Datagram("x".to_bytes(), "127.0.0.1:99999")))?
	return expect_equal(kind_of(e), "EINVAL")
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
