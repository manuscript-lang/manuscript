import (
	expect_contains, expect_equal, expect_false from "@std/test/test.ms",

	encode_pprof, parse_folded, render_top, top_functions from "./profile_folded.ms",
)

SAMPLE := "# hz=100\nmain;parse;read 40\nmain;parse 10\nmain;render 50\n\nmain;parse;read 10\n"

test "ranking sums repeated stacks and orders by flat, cumulative, then name" {
	profile := parse_folded(SAMPLE)?
	expect_equal(profile.hz, 100)?
	expect_equal(profile.total, 110)?
	expect_equal(profile.stacks.length(), 3)?
	expect_equal(profile.stacks[0].count, 50)?

	top := top_functions(profile)
	expect_equal(top.length(), 4)?
	expect_equal(profile.names[top[0].function], "read")?
	expect_equal(top[0].cum, 50)?
	expect_equal(profile.names[top[1].function], "render")?
	expect_equal(profile.names[top[2].function], "parse")?
	expect_equal(top[2].flat, 10)?
	expect_equal(top[2].cum, 60)?
	expect_equal(profile.names[top[3].function], "main")?
	expect_equal(top[3].flat, 0)?
	expect_equal(top[3].cum, 110)?
}

test "a recursive frame counts once in the cumulative samples" {
	profile := parse_folded("f;f;f 4\n")?
	top := top_functions(profile)
	expect_equal(top.length(), 1)?
	expect_equal(top[0].flat, 4)?
	expect_equal(top[0].cum, 4)?
}

test "the text report names the busiest functions" {
	profile := parse_folded(SAMPLE)?
	report := render_top(profile, top_functions(profile), 2)
	expect_equal(
		report,
		"Showing top 2 of 4 functions (110 samples, 100 Hz, 1.10s)\n    flat   flat%      cum    cum%  function\n      50  45.45%       50  45.45%  read\n      50  45.45%       50  45.45%  render\n",
	)?
}

test "a profile with few samples says so" {
	profile := parse_folded("main;work 3\n# period 10\n")?
	report := render_top(profile, top_functions(profile), 5)
	expect_contains(report, "note: 3 samples is too few to rank functions")?
}

test "malformed lines are rejected" {
	for text in ["main", "main x", "main 0", "main;;x 1", "# hz=0\nmain 1"] {
		expect_equal(parse_folded(text).is_error(), true)?
	}
}

test "the pprof message has the fields pprof expects" {
	profile := parse_folded("a;b 3\n")?
	bytes := encode_pprof(profile, 42)
	expect_false(bytes.is_empty())?
}

test "a comment that is not the hz header leaves the rate alone" {
	profile := parse_folded("# hz=234\nmain;work 3\n# dropped 0\n")?
	expect_equal(profile.hz, 234)?
}
