// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.process.run

// Reports build prerequisites without downloading or changing the checkout
// (`make doctor`). Usage: ms run tools/doctor.ms
import (
	stdout from "@std/io/io.ms",
	read_file from "@std/os/fs.ms",

	capture, env, host, works from "./lib.ms",
)

fn say(ok Bool, ok_text, missing_text String) Bool {
	if ok {
		print(f"OK      {ok_text}")
	} else {
		print(f"MISSING {missing_text}")
	}

	return ok
}

// Whether `version` ("0.146.7") is at least 0.146.7.
// Whether `hugo version` output names an extended build new enough for the book.
fn hugo_usable(output String) Bool {
	fields := output.split(" ")
	return (
		output.contains("extended")
		and fields.length() > 1
		and hugo_new_enough(fields[1].replace("v", ""))
	)
}

fn hugo_new_enough(version String) Bool {
	parts := version.split("-")[0].split("+")[0].split(".")
	if parts.length() < 3 { return false }

	major := parts[0].parse_int() or 0
	minor := parts[1].parse_int() or 0
	patch := parts[2].parse_int() or 0
	return major > 0 or minor > 146 or (minor == 146 and patch >= 7)
}

// 1 when a tool is missing (`say` reported it), else 0.
fn missed(found Bool) Int {
	return if found { 0 } else { 1 }
}

// Missing among git, tar, Node at the pinned version, cmake, ninja, clang and Python.
fn missing_build_tools() Int {
	var failed = ["git", "tar"].map(
		command => missed(say(works(command, ["--version"]), command, command))
	).sum()
	expected_node := (read_file(".node-version").wait().get().decode_utf8() or "").trim()
	node := capture("node", ["--version"]).trim()
	failed += missed(
		say(
			node == f"v{expected_node}",
			f"Node {expected_node}",
			f"Node {expected_node} (install the version in .node-version)",
		)
	)
	failed += ["cmake", "ninja"].map(
		command => missed(
			say(
				works(command, ["--version"]),
				command,
				f"{command} (builds ms: cmake --preset ci)",
			)
		)
	).sum()
	failed += missed(
		say(
			works("clang", ["--version"]),
			"clang",
			"clang (the C compiler the ci preset builds with)",
		)
	)
	failed += missed(
		say(
			works("python3", ["--version"]) or works(
				"python",
				["--version"],
			),
			"Python 3 (debugger helper tests)",
			"Python 3 (needed by the debugger helper tests in tools/debugger)",
		)
	)
	return failed
}

// 1 when Hugo Extended at the needed version is missing.
fn missing_hugo() Int {
	hugo := env("HUGO", "hugo")
	hugo_output := capture(hugo, ["version"])

	if hugo_usable(hugo_output) {
		void stdout().write(hugo_output).get()
		return 0
	}

	print("MISSING Hugo Extended 0.146.7 or newer (book checks)")
	return 1
}

// 1 when the platform's packaging or C compiler tool is missing.
fn missing_platform_tool() Int {
	if host() == "windows" {
		return missed(say(works("7z", ["i"]), "7z (packaging)", "7z (packaging)"))
	}
	return missed(
		say(
			works("cc", ["--version"]),
			"C compiler (building ms from source; running ms needs none on Linux)",
			"C compiler (building ms from source: ring)",
		)
	)
}

fn main() Int {
	failed := missing_build_tools() + missing_hugo() + missing_platform_tool()
	if failed > 0 { return 1 }

	return 0
}
