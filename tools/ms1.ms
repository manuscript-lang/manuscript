// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// Builds the self-hosted compiler (`make ms1`, `make ms2`). `ms1` has the C ms build
// it, `ms2` has ms1 build itself again; both land in
// .artifacts/bootstrap/ms/bin next to the unpacked distribution archive, which holds
// the runtime, LLVM, Cranelift and lld they link programs with, so they run as they
// are. MS names the C ms (default .artifacts/build/ci/src/cli/ms). Usage:
// ms run tools/ms1.ms -- ms1|ms2
import (
	arguments, working_directory from "@std/os/env.ms",

	note, tool_ms from "./lib.ms",
	build_ms1, build_ms2 from "./selfhost.ms",
)

fn main() Int {
	root := working_directory().get()
	ms := tool_ms(root)
	which := arguments().get_or(0, "ms1")
	built := if which == "ms2" { build_ms2(root, ms) } else { build_ms1(root, ms) }
	if built.is_empty() { return 1 }

	note(f"built {built}")
	return 0
}
