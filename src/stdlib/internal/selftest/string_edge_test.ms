// Guard-page tests: string operations read nothing past the end of a string. They need
// `msrt_test_edge_string`, so they live in the library's own tree (run by the `std_selftest` ctest).

import (
	expect_equal from "@std/test/test.ms",

	msrt_test_edge_string from "@std/internal/abi/process.ms",
)

// Whether `[a, b)` lies inside the text on scalar boundaries, so `view` accepts it and
// equals `slice`.
fn whole_range(text &String, a, b UInt) Bool {
	n := text.length()
	if b < a or b > n { return false }

	return (
		(a == n or text.scalar_at(a, -1) != -1)
		and (b == n or text.scalar_at(b, -1) != -1)
	)
}

// A string owes nothing after its last byte: these texts end where the next page is
// unreadable, so a fast path that reads the byte after the end (to find a scalar
// boundary) faults on every run.
test "slice and view to the end of a string read no byte past it" {
	var text = ""
	var i = 0

	while i < 24 {
		text = f"{text}é"

		edge := msrt_test_edge_string(text)
		n := edge.length()
		var from UInt = 0

		while from <= n {
			expect_equal(edge.slice(from, n).length(), n - (from + from % 2))?
			expect_equal(edge.slice(from, n), text.slice(from, n))?
			from += 1
		}

		var at UInt = 0

		while at <= n {
			if whole_range(edge, at, n) {
				expect_equal(edge.view(at, n).clone(), text.slice(at, n))?
			}
			at += 1
		}

		i += 1
	}
}

// The same texts through the other string operations that have a fast path: each result
// must equal the one from an ordinary copy, and none may read past the end.
test "string operations read no byte past the end of a string" {
	var text = ""
	var i = 0

	while i < 40 {
		text = f"{text}{if i % 3 == 0 { "é" } else { "a" }}"

		edge := msrt_test_edge_string(text)
		same := text.clone()
		expect_equal(edge == same, true)?
		expect_equal(edge < same, false)?
		expect_equal(edge.contains("a"), same.contains("a"))?
		expect_equal(edge.starts_with("é"), same.starts_with("é"))?
		expect_equal(edge.ends_with("a"), same.ends_with("a"))?
		expect_equal(edge.index_of("é"), same.index_of("é"))?
		expect_equal(edge.trim(), same.trim())?
		expect_equal(edge.upper(), same.upper())?
		expect_equal(edge.replace("a", "b"), same.replace("a", "b"))?
		expect_equal(edge.split("é").length(), same.split("é").length())?
		expect_equal(f"{edge}{edge}", f"{same}{same}")?
		expect_equal(edge.chars().map(c => c.length()).sum(), same.length())?
		i += 1
	}
}
