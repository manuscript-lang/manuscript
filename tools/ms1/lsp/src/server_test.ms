// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

import (
	canonicalize, remove, temporary_directory, write_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	expect_equal, expect_true from "@std/test/test.ms",

	FrameReader, frame from "./rpc.ms",
	server_new from "./server.ms",
	path_to_uri from "./uri.ms",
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

test "a request before initialize is refused, shutdown then exit ends with 0" {
	var server = server_new("1.0")
	early := server.handle(
		"{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"textDocument/hover\"}", null
	)
	expect_equal(
		early.messages[0],
		"{\"jsonrpc\":\"2.0\",\"id\":7,\"error\":{\"code\":-32002,\"message\":\"server not initialized\"}}",
	)?

	init := server.handle(
		"{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}", null
	)
	expect_true(
		init.messages[0].contains(
			"\"serverInfo\":{\"name\":\"manuscript\",\"version\":\"1.0\"}"
		)
	)?

	down := server.handle(
		"{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"shutdown\"}", null
	)
	expect_equal(down.messages[0], "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":null}")?
	expect_equal(
		server.handle("{\"jsonrpc\":\"2.0\",\"method\":\"exit\"}", null).status, 0
	)?
}

test "exit before shutdown ends with 1; unknown methods and bad JSON get errors" {
	var server = server_new("1.0")
	void server.handle("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\"}", null)

	unknown := server.handle(
		"{\"jsonrpc\":\"2.0\",\"id\":\"a\",\"method\":\"nope\"}", null
	)
	expect_equal(
		unknown.messages[0],
		"{\"jsonrpc\":\"2.0\",\"id\":\"a\",\"error\":{\"code\":-32601,\"message\":\"method not supported\"}}",
	)?

	bad := server.handle("{", null)
	expect_true(bad.messages[0].contains("-32700"))?
	expect_equal(
		server.handle("{\"jsonrpc\":\"2.0\",\"method\":\"exit\"}", null).status, 1
	)?
}

test "didChange re-analyzes dependents and skips unrelated open documents" {
	root := temporary_directory("ms-lsp-deps-")?
	lib_path := lexical_path(root.clone()).join(["lib.ms"]).text
	app_path := lexical_path(root.clone()).join(["app.ms"]).text
	other_path := lexical_path(root.clone()).join(["other.ms"]).text
	write_file(lib_path.clone(), "export fn val() Int => 1\n").wait()?
	write_file(
		app_path.clone(), "import val from \"./lib.ms\"\nfn main() Int => val()\n"
	).wait()?
	write_file(other_path.clone(), "fn alone() Int => 2\n").wait()?

	lib_canon := canonicalize(lib_path)?
	app_canon := canonicalize(app_path)?
	other_canon := canonicalize(other_path)?
	lib_uri := path_to_uri(lib_canon)
	app_uri := path_to_uri(app_canon)
	other_uri := path_to_uri(other_canon)
	var server = server_new("1.0")
	void server.handle(
		"{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}", null
	)

	// Open all three files cleanly.
	void server.handle(
		"{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":\""
		+ lib_uri
		+ "\",\"version\":1,\"text\":\"export fn val() Int => 1\\n\"}}}",
		null,
	)
	void server.handle(
		"{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":\""
		+ app_uri
		+ "\",\"version\":1,\"text\":\"import val from \\\"./lib.ms\\\"\\nfn main() Int => val()\\n\"}}}",
		null,
	)
	void server.handle(
		"{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":\""
		+ other_uri
		+ "\",\"version\":1,\"text\":\"fn alone() Int => 2\\n\"}}}",
		null,
	)

	// Verify dependency sets recorded on open docs.
	app_doc := server.docs.get(app_uri)
	expect_true(app_doc != null)?

	if app_doc != null {
		expect_true(app_doc.deps.contains(lib_canon))?
		expect_true(not app_doc.deps.contains(other_canon))?
	}

	other_doc := server.docs.get(other_uri)
	expect_true(other_doc != null)?
	if other_doc != null {
		expect_true(not other_doc.deps.contains(lib_canon))?
	}

	// Break lib's return type: app must receive a new type diagnostic, other must not.
	changed := server.handle(
		"{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didChange\",\"params\":{\"textDocument\":{\"uri\":\""
		+ lib_uri
		+ "\",\"version\":2},\"contentChanges\":[{\"text\":\"export fn val() String => \\\"hi\\\"\\n\"}]}}",
		null,
	)
	var saw_app_err = false
	var saw_other = false

	for msg in changed.messages {
		if msg.contains(app_uri) and msg.contains("String") { saw_app_err = true }
		if msg.contains(other_uri) { saw_other = true }
	}

	expect_true(saw_app_err)?
	expect_true(not saw_other)?

	// Editing other does not republish app or lib.
	edit_other := server.handle(
		"{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didChange\",\"params\":{\"textDocument\":{\"uri\":\""
		+ other_uri
		+ "\",\"version\":2},\"contentChanges\":[{\"text\":\"fn alone() Int => 3\\n\"}]}}",
		null,
	)
	expect_equal(edit_other.messages.length(), 1)?
	expect_true(edit_other.messages[0].contains(other_uri))?

	// Closing lib reverts it to the clean disk copy, clearing app's diagnostic without
	// touching other.
	closed := server.handle(
		"{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didClose\",\"params\":{\"textDocument\":{\"uri\":\""
		+ lib_uri
		+ "\"}}}",
		null,
	)
	var app_cleared = false
	var saw_other_on_close = false

	for msg in closed.messages {
		if msg.contains(app_uri) and msg.contains("\"diagnostics\":[]") {
			app_cleared = true
		}
		if msg.contains(other_uri) { saw_other_on_close = true }
	}

	expect_true(app_cleared)?
	expect_true(not saw_other_on_close)?
	void remove(root, true)
}
