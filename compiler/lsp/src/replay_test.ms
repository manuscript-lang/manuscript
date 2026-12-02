// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read

import (
	working_directory from "@std/os/env.ms",
	canonicalize from "@std/os/fs.ms",
	expect_true from "@std/test/test.ms",

	replay, replays_places from "./replay.ms",
)

// The recorded sessions of tests/lsp this server replays exactly. Add a case here as
// the server learns it.
// `ms test` runs in the package directory; the cases are two levels up.
fn cases_root() String => canonicalize(working_directory().get() + "/../../tests/lsp").get()

PASSING List[String] := ["double_initialize", "outline", "navigate"]

test "the recorded sessions in PASSING replay exactly" {
	base := cases_root()

	for name in PASSING {
		result := replay(base + "/" + name, "$VERSION")
		if result.actual != result.expected {
			print(f"{name}: expected {result.expected} got {result.actual}")
		}
		expect_true(result.failed == "" and not result.expected.is_empty())?
		expect_true(result.actual == result.expected)?
	}
}

// Sessions whose diagnostics agree on where they are reported, not yet on their
// wording.
PLACES List[String] := ["basic", "editing"]

test "the recorded sessions in PLACES replay with the same diagnostic places" {
	base := cases_root()
	for name in PLACES {
		expect_true(replays_places(base + "/" + name, "$VERSION"))?
	}
}

// Completion answers every request of its session but the method list of a built-in
// type (`"id":100`), which waits for the bundled declarations to be indexed.
test "completion replays except the built-in method list" {
	base := cases_root()
	result := replay(base + "/completion", "$VERSION")
	expect_true(result.failed == "")?

	for i in 0..result.expected.length() {
		line := result.expected[i]
		if not line.contains(
			"\"result\":["
		) or line.contains("\"id\":100,") { continue }

		expect_true(result.actual[i] == line)?
	}
}
