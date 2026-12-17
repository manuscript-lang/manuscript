// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// Builds ms1 through the same entry point as ms1.ms, then builds and runs the
// repository's hello project with both native backends. Run from the repository
// root with `ms run tools/ms1/scripts/smoke.ms` after building the C distribution.
import (
	run, working_directory from "@std/os/process.ms",

	exe, note, run_program from "./lib.ms",
	build_ms1, prefix from "./selfhost.ms",
)

fn main() Int {
	root := working_directory().get()
	ms1 := build_ms1(root)
	if ms1.is_empty() { return 1 }

	for build_type in ["Release", "Debug"] {
		output := f"{prefix(root)}/bin/hello-{build_type}{exe()}"
		code := run_program(
			ms1,
			[
				"build", "examples/hello/ms.toml", "--build-type", build_type.clone(),
				"-o", output.clone()
			],
		)
		if code != 0 { return code }

		result := run(output, ["one", "two"]).wait()

		if result.is_error() {
			note(f"cannot run the {build_type} hello executable")
			return 1
		}

		child := result.get()
		stdout := child.stdout.decode_utf8() or ""
		stderr := child.stderr.decode_utf8() or ""

		if child.exit_code != 0 or stdout != "Arguments: 2\n" or stderr != "" {
			note(
				f"{build_type} hello: exit {child.exit_code}, stdout {stdout}, stderr {stderr}"
			)
			return 1
		}

		note(f"{build_type} hello passed")
	}

	return 0
}
