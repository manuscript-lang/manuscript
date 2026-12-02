import (
	expect_equal from "@std/test/test.ms",

	StdSource, guide_build from "./guide.ms",
	guide_snapshot from "./guide_json.ms",
)

test "prints the snapshot of one function as versioned JSON" {
	source := """
		// Adds one.
		// ms: effect std.fs.read
		export fn plus_one(n Int) Int {
			return n + 1
		}
	"""
	modules := guide_build([StdSource("math/plus.ms", source)])
	text := guide_snapshot(modules.filter(m => m.path == "@std/math/plus.ms"))?
	expect_equal(
		text,
		"{\n  \"format\": 2,\n  \"modules\": [\n    {\n      \"path\": \"@std/math/plus.ms\",\n      \"declarations\": [\n        {\n          \"name\": \"plus_one\",\n          \"kind\": \"fn\",\n          \"doc\": \"Adds one.\",\n          \"declaration\": \"fn plus_one(n Int) Int { ... }\\n\",\n          \"effects\": [\n            \"std.fs.read\"\n          ]\n        }\n      ]\n    }\n  ]\n}\n",
	)?
}
