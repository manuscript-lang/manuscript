// conform: tags=promises,cancellation,stdlib-crypto,stdlib-fs,stdlib-http,stdlib-net,tier-io
// conform: phase=test
// ms: allow_effect std.net.connect
// Regression tests for Round 7 runtime fixes:
// 1. OpenSSL 3 empty-Bytes handling in streaming HMAC, HKDF, and Poly1305
// 2. ms_pool_run_shielded / fs_stream.c with expired task->read_limit
// 3. Shielded ms_promise_end teardown under already-expired task->read_limit
// 4. ms_group_next (PromiseGroup) inside timed ReadStream without spin
// 5. http_curl.c response.body.next(timeout: ...) returning ETIMEDOUT promptly
import (
	Bytes from "@std/bytes.ms",
	promise, wait_all from "@std/concurrency/promise.ms",
	poly1305 from "@std/crypto/chacha20poly1305.ms",
	HashAlgorithm from "@std/crypto/crypto.ms",
	ReadStream from "@std/io/io.ms",
	HttpMethod from "@std/net/http.ms",
	http_client, listen from "@std/net/net.ms",
	open_read, temporary, write_file from "@std/os/fs.ms",
	expect_equal, expect_true from "@std/test/test.ms",
	milliseconds, monotonic, nanoseconds, sleep from "@std/time.ms",
)

test "empty Bytes works in streaming HMAC, HKDF, and Poly1305" {
	empty := Bytes()
	msg := "hello".to_bytes()
	oneshot := HashAlgorithm.Sha256.hmac(empty, msg)?
	expect_equal(oneshot.length(), 32)?

	var h = HashAlgorithm.Sha256.hmac_hasher(empty)
	h.update(msg)

	streamed := h.finish()
	expect_equal(streamed.length(), 32)?
	expect_equal(streamed, oneshot)?

	// Restarting after finish with empty message also yields valid 32-byte MAC.
	expect_equal(h.finish(), HashAlgorithm.Sha256.hmac(empty, empty)?)?

	okm := HashAlgorithm.Sha256.hkdf(empty, empty, empty, 32)?
	expect_equal(okm.length(), 32)?

	key32 := "0123456789abcdef0123456789abcdef".to_bytes()
	tag := poly1305(key32, empty)?
	expect_equal(tag.length(), 16)?
}

test "timed file ReadStream.next with zero/tiny timeout does not UAF or leak" {
	dir := temporary("read-limit-file-")?
	path := f"{dir.path()}/payload.txt"
	write_file(path, "hello world ".repeat(100)).wait()?

	var i = 0

	while i < 8 {
		var f = open_read(path)?
		var s = f.reader()?
		res := s.next(timeout: nanoseconds(0))
		if res.is_error() { expect_equal(res.err().kind, "ETIMEDOUT")? }
		i += 1
	}
}

type ShieldedDropSource {
	ran Bool = false
}

fn var ShieldedDropSource.next() Int?! {
	// Spawn a background promise taking 25ms, sleep past the outer 5ms read_limit, then
	// drop the running promise to enter shielded ms_promise_end while read_limit has
	// passed.
	p := promise(
		() => {
			void sleep(milliseconds(25)).wait()
			return ok(1)
		}
	)

	void sleep(milliseconds(10)).wait()
	self.ran = true

	_p := p
	return ok(1)
}

fn move ShieldedDropSource.close() Void! {
	return ok(void)
}

test "shielded promise teardown does not spin when task read_limit has passed" {
	var s = ReadStream[Int](ShieldedDropSource())
	started := monotonic()
	got := s.next(timeout: milliseconds(5))?
	elapsed := monotonic().difference(started)
	expect_equal(got, 1)?
	expect_true(elapsed.compare(milliseconds(500)) < 0)?
}

type WaitAllSource {
	done Bool = false
}

fn var WaitAllSource.next() Int?! {
	// Timer promises are not runnable inline, so wait_all parks in ms_group_next
	// while the outer 5ms read_limit elapses.
	void wait_all([sleep(milliseconds(2000)), sleep(milliseconds(3000))])?
	self.done = true
	return ok(42)
}

fn move WaitAllSource.close() Void! {
	return ok(void)
}

test "group wait inside timed ReadStream returns ETIMEDOUT promptly" {
	var s = ReadStream[Int](WaitAllSource())
	started := monotonic()
	got := s.next(timeout: milliseconds(5))
	elapsed := monotonic().difference(started)

	match got {
		ok(_) => expect_true(false)?
		error(err) => expect_equal(err.kind, "ETIMEDOUT")?
	}

	expect_true(elapsed.compare(milliseconds(500)) < 0)?
}

test "HTTP response.body.next(timeout:) returns ETIMEDOUT promptly on stalled body" {
	var listener = listen("127.0.0.1:0")?
	addr := listener.address()

	server := promise(
		() => {
			var conn = listener.accept().wait()?
			void conn.input.next(timeout: milliseconds(2000))
			conn.output.write(
				"HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\n".to_bytes()
			)?
			conn.output.flush()?
			void sleep(milliseconds(300)).wait()
			return ok(void)
		}
	)

	var client = http_client()?
	var resp = client.request(HttpMethod.Get, f"http://{addr}/slow")?
	started := monotonic()
	chunk := resp.body.next(timeout: milliseconds(30))
	elapsed := monotonic().difference(started)
	expect_true(chunk.is_error())?
	expect_equal(chunk.err().kind, "ETIMEDOUT")?
	expect_true(elapsed.compare(milliseconds(250)) < 0)?
	resp.close()?
	client.close()?
	void server.wait()
	listener.close()?
}
