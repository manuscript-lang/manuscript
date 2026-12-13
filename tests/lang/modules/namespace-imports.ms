// conform: tags=modules,formatter
// conform: phase=test,parse
// Tests module namespace imports (`import * as ns from "..."`) across functions,
// constants, types, constructors, enums, and match arms.

import (
	* as math from "@std/math/math.ms",
	* as fs from "@std/os/fs.ms",
	expect_equal, expect_true from "@std/test/test.ms",
	* as time from "@std/time.ms",
)

fn make_duration(ms Int) time.Duration {
	return time.milliseconds(ms)
}

fn describe_kind(k fs.FileKind) Int {
	return match k {
		fs.FileKind.File => 1
		fs.FileKind.Directory => 2
		_ => 0
	}
}

test "namespace imports resolve functions, constants, types, and enums" {
	d := make_duration(250)
	expect_equal(d.to_milliseconds(), 250)?
	expect_true(math.pi > 3.14 and math.pi < 3.15)?
	expect_equal(math.sqrt(9.0), 3.0)?
	expect_equal(describe_kind(fs.FileKind.File), 1)?
	expect_equal(describe_kind(fs.FileKind.Directory), 2)?
	expect_equal(describe_kind(fs.FileKind.Symlink), 0)?
}
