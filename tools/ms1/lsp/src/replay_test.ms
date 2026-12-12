// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read

import (
	canonicalize from "@std/os/fs.ms",
	working_directory from "@std/os/process.ms",
	expect_true from "@std/test/test.ms",

	replay, replays_places from "./replay.ms",
)

// The recorded sessions of tests/lsp this server replays exactly. Add a case here as
// the server learns it.
// `ms test` runs in the package directory; the cases are two levels up.
fn cases_root() String => canonicalize(
	working_directory().get() + "/../../../tests/lsp"
).get()

PASSING List[String] := [
	"double_initialize", "outline", "navigate", "hover_declarations"
]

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

// Completion answers every request of its session; the diagnostics around it are
// compared in PLACES.
test "completion replays every result" {
	base := cases_root()
	result := replay(base + "/completion", "$VERSION")
	expect_true(result.failed == "")?

	for i in 0..result.expected.length().to_int_wrapping() {
		line := result.expected[i]
		if not line.contains("\"result\":[") { continue }

		expect_true(result.actual[i] == line)?
	}
}

// Signature help of the recorded sessions. Not yet answered: a generic call with its
// type arguments inferred (`first[Int]`), a prelude function, and a function value.
SIGNATURE_GAPS List[String] := [
	"signature:7", "signature_forms:2", "signature_forms:4", "signature_forms:12"
]

test "signature help replays every result but the known gaps" {
	base := cases_root()

	for name in ["signature", "signature_forms"] {
		result := replay(base + "/" + name, "$VERSION")
		expect_true(result.failed == "")?

		for i in 0..result.expected.length().to_int_wrapping() {
			line := result.expected[i]
			if not line.contains("\"result\":") or not line.contains("\"id\":") {
				continue
			}

			skipped := SIGNATURE_GAPS.filter(
				gap => (
					gap.starts_with(f"{name}:")
					and line.contains(
						f"\"id\":{gap.slice(name.length() + 1, gap.length())},"
					)
				)
			)
			if not skipped.is_empty() { continue }

			expect_true(result.actual[i] == line)?
		}
	}
}

test "inlay hints and type definitions replay every result" {
	result := replay(cases_root() + "/hints", "$VERSION")
	expect_true(result.failed == "")?

	for i in 0..result.expected.length().to_int_wrapping() {
		line := result.expected[i]
		if not line.contains("\"result\":[") { continue }

		expect_true(result.actual[i] == line)?
	}
}

test "workspace replay" {
	result := replay(cases_root() + "/workspace", "$VERSION")
	expect_true(result.failed == "")?

	for i in 0..result.expected.length().to_int_wrapping() {
		line := result.expected[i]
		if not [2, 3, 4, 5, 7, 8, 9].any(n => line.contains(f"\"id\":{n},")) {
			continue
		}

		expect_true(result.actual[i] == line)?
	}
}

test "code actions replay every result" {
	result := replay(cases_root() + "/actions", "$VERSION")
	expect_true(result.failed == "")?

	for i in 0..result.expected.length().to_int_wrapping() {
		line := result.expected[i]
		if not line.contains("\"result\":[") { continue }

		expect_true(result.actual[i] == line)?
	}
}

test "bundled standard library replays every result" {
	base := cases_root()

	for name in ["stdlib_navigation", "stdlib", "stdlib_normalized_uri"] {
		result := replay(base + "/" + name, "$VERSION")
		expect_true(result.failed == "")?

		for i in 0..result.expected.length().to_int_wrapping() {
			line := result.expected[i]
			if not line.contains("\"id\":") { continue }

			expect_true(result.actual[i] == line)?
		}
	}
}

test "definitions of members replay across files" {
	result := replay(cases_root() + "/multi_file_navigation", "$VERSION")
	expect_true(result.failed == "")?

	for i in 0..result.expected.length().to_int_wrapping() {
		line := result.expected[i]
		if not [2, 3, 4, 5, 6, 7, 8, 10].any(n => line.contains(f"\"id\":{n},")) {
			continue
		}

		expect_true(result.actual[i] == line)?
	}
}

test "import paths and names replay" {
	result := replay(cases_root() + "/imports", "$VERSION")
	expect_true(result.failed == "")?

	for i in 0..result.expected.length().to_int_wrapping() {
		line := result.expected[i]
		if not [2, 3, 4, 5, 6, 7, 8, 9, 10].any(n => line.contains(f"\"id\":{n},")) {
			continue
		}

		expect_true(result.actual[i] == line)?
	}
}

test "import paths and names replay" {
	result := replay(cases_root() + "/imports", "$VERSION")
	expect_true(result.failed == "")?

	for i in 0..result.expected.length().to_int_wrapping() {
		line := result.expected[i]
		if not [2, 3, 4, 5, 6, 7].any(n => line.contains(f"\"id\":{n},")) { continue }

		expect_true(result.actual[i] == line)?
	}
}

test "expression hover replays literals and operators" {
	result := replay(cases_root() + "/expression_hover", "$VERSION")
	expect_true(result.failed == "")?

	for i in 0..result.expected.length().to_int_wrapping() {
		line := result.expected[i]
		if not [2, 3, 4, 5].any(n => line.contains(f"\"id\":{n},")) { continue }

		expect_true(result.actual[i] == line)?
	}
}

test "hover forms replay members and labels" {
	result := replay(cases_root() + "/hover_forms", "$VERSION")
	expect_true(result.failed == "")?

	for i in 0..result.expected.length().to_int_wrapping() {
		line := result.expected[i]
		if not [2, 3, 4, 5, 6, 7, 8, 9, 18, 19, 20, 21, 22, 23].any(
			n => line.contains(f"\"id\":{n},")
		) {
			continue
		}

		if result.actual[i] != line { print(f"EXP {line}\nGOT {result.actual[i]}") }
		expect_true(result.actual[i] == line)?
	}
}
