import (
	Os, os from "@std/os/system.ms",
	expect_equal from "@std/test/test.ms",

	label as deep_label from "./deep.ms",
	label from "./where.ms",
)

test "an import loads the file named for the OS, then the shared family, then the plain file" {
	expected := match os() {
		Os.Linux => "linux"
		Os.Macos => "posix"
		Os.Windows => "windows"
		_ => "plain"
	}

	expect_equal(label(), expected)?
}

test "a file named for the OS and the CPU is tried first" {
	expected := if os() == Os.Linux { "linux-cpu" } else { "fallback" }
	expect_equal(deep_label(), expected)?
}
