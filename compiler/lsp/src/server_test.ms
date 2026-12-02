import (
	expect_equal, expect_true from "@std/test/test.ms",

	FrameReader, frame, json_quote from "./rpc.ms",
	server_new from "./server.ms",
)

test "a frame is cut out of split reads" {
	var reader = FrameReader()
	wire := frame("{\"a\":1}") + frame("{\"b\":2}")
	bytes := wire.to_bytes()
	reader.push(bytes.slice(0, 10)?)
	expect_true(reader.next() == null)?
	reader.push(bytes.slice(10, bytes.length())?)
	expect_equal(reader.next() or "", "{\"a\":1}")?
	expect_equal(reader.next() or "", "{\"b\":2}")?
	expect_true(reader.next() == null)?
	expect_equal(reader.failed, "")?
}

test "a bad Content-Length fails the reader" {
	var reader = FrameReader()
	reader.push("Content-Length: x\r\n\r\n".to_bytes())
	expect_true(reader.next() == null)?
	expect_equal(reader.failed, "invalid Content-Length")?
}

test "json_quote escapes control characters" {
	expect_equal(json_quote("a\"b\\c\nd\te"), "\"a\\\"b\\\\c\\nd\\te\"")?
}

test "a request before initialize is refused, shutdown then exit ends with 0" {
	var server = server_new("1.0")
	early := server.handle(
		"{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"textDocument/hover\"}",
		null,
	)
	expect_equal(
		early.messages[0],
		"{\"jsonrpc\":\"2.0\",\"id\":7,\"error\":{\"code\":-32002,\"message\":\"server not initialized\"}}",
	)?

	init := server.handle(
		"{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}",
		null,
	)
	expect_true(
		init.messages[0].contains(
			"\"serverInfo\":{\"name\":\"manuscript\",\"version\":\"1.0\"}"
		)
	)?

	down := server.handle(
		"{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"shutdown\"}",
		null,
	)
	expect_equal(down.messages[0], "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":null}")?
	expect_equal(
		server.handle("{\"jsonrpc\":\"2.0\",\"method\":\"exit\"}", null).status,
		0,
	)?
}

test "exit before shutdown ends with 1; unknown methods and bad JSON get errors" {
	var server = server_new("1.0")
	void server.handle("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\"}", null)

	unknown := server.handle(
		"{\"jsonrpc\":\"2.0\",\"id\":\"a\",\"method\":\"nope\"}",
		null,
	)
	expect_equal(
		unknown.messages[0],
		"{\"jsonrpc\":\"2.0\",\"id\":\"a\",\"error\":{\"code\":-32601,\"message\":\"method not supported\"}}",
	)?

	bad := server.handle("{", null)
	expect_true(bad.messages[0].contains("-32700"))?
	expect_equal(
		server.handle("{\"jsonrpc\":\"2.0\",\"method\":\"exit\"}", null).status,
		1,
	)?
}
