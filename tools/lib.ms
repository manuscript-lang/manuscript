// Shared helpers for the repository tools in this directory. Run a tool from the
// repository root with `ms run tools/<name>.ms [-- arguments]`.
import (
	Bytes from "@std/bytes.ms",
	HashAlgorithm from "@std/crypto/crypto.ms",
	hex_encode from "@std/data/encoding.ms",
	JsonValue, parse from "@std/data/json.ms",
	stderr from "@std/io/io.ms",
	env_vars, set_env from "@std/os/env.ms",
	read_file from "@std/os/fs.ms",
	SpawnOptions, Stdio, run, spawn, working_directory from "@std/os/process.ms",
	Os, architecture, os, system_info from "@std/os/system.ms",
)

// `linux`, `macos` or `windows`.
export fn host() String {
	family := os()
	if family == Os.Macos { return "macos" }
	if family == Os.Windows { return "windows" }

	return "linux"
}

// `.exe` on Windows, else empty.
export fn exe() String {
	if host() == "windows" { return ".exe" }
	return ""
}

// The distribution OS name used by archives: `linux`, `darwin` or `windows`.
export fn dist_os() String {
	if host() == "macos" { return "darwin" }
	return host()
}

// The distribution architecture name: `amd64` or `arm64`. The runtime reports the
// architecture ms was built for; `uname -m` in an MSYS2 shell on Windows arm64 runs as
// an emulated x86-64 process and says `x86_64`.
export fn dist_arch() String {
	if architecture() == "arm64" { return "arm64" }
	return "amd64"
}

// Prints `message` and a newline to standard error.
// ms: allow_effect std.console.write
export fn note(message &String) Void {
	void stderr().write(f"{message}\n").get()
}

// The value of environment variable `name`, or `fallback`.
// ms: allow_effect std.env.read
export fn env(name, fallback &String) String {
	all := env_vars().get_or(Map[String, String]())
	value := all.get(name)
	if value != null { return value.clone() }

	return fallback.clone()
}

// A process exit status limited to what `main` may return.
export fn status(code Int) Int {
	if code < 0 or code > 125 { return 125 }
	return code
}

// Runs `program` with the parent's streams and returns its exit status; the PATH is
// searched. A program that cannot start, or one that ends with a status above 125,
// reports 125.
// ms: allow_effect std.console.write
// ms: allow_effect std.process.run
export fn run_program(program &String, arguments &List[String]) Int {
	return run_program_in(program, arguments, null)
}

// `run_program` in the directory `cwd` (the caller's when none). A path with a drive
// letter in an argument reads as `host:file` to GNU tar, so a caller on Windows names
// files relative to `cwd` instead.
// ms: allow_effect std.console.write
// ms: allow_effect std.process.run
export fn run_program_in(program &String, arguments &List[String], cwd &String?) Int {
	if child := spawn(
		program,
		arguments,
		SpawnOptions(
			stdin: Stdio.Null, stdout: Stdio.Inherit, stderr: Stdio.Inherit,
			cwd: cwd.clone()
		),
	) {
		return status(child.wait().clone().get_or(125))
	}

	note(f"cannot start {program}")
	return 125
}

// Runs `program` and returns its standard output; empty when it cannot run or fails.
// ms: allow_effect std.process.run
export fn capture(program &String, arguments &List[String]) String {
	if out := run(program, arguments).wait() {
		if out.exit_code == 0 { return (out.stdout.decode_utf8() or "").clone() }
	}
	return ""
}

// Whether `program` runs and exits zero with `arguments`.
// ms: allow_effect std.process.run
export fn works(program &String, arguments &List[String]) Bool {
	if out := run(program, arguments).wait() { return out.exit_code == 0 }
	return false
}

// The SHA-256 of the file at `path` as lowercase hex.
// ms: allow_effect std.fs.read
export fn file_sha256(path &String) String {
	data := read_file(path, max_bytes: 134217728).wait().get()
	return hex_encode(HashAlgorithm.Sha256.digest(data))
}

// Builds the counting runtime (`cmake --preset stats`: live blocks, parks and copies
// printed on standard error at exit, see design/proposals/c-runtime-stats-variant.md)
// and points MS_RUNTIME at it, so the tools run the programs with the ci build's ms
// linked against the counting archives. Only the project's own runtime archives are
// rebuilt: the vendored libraries come from the ci tree. Returns a nonzero status when
// a build fails.
// ms: allow_effect std.console.write
// ms: allow_effect std.env.write
// ms: allow_effect std.fs.read
// ms: allow_effect std.process.read
// ms: allow_effect std.process.run
export fn use_stats_runtime() Int {
	if build_stats() != 0 { return 1 }

	root := working_directory().get()
	stats := f"{root}/.artifacts/build/stats"
	separator := if host() == "windows" { ";" } else { ":" }
	archives := stats_archives(root, stats, separator)
	void set_env("MS_RUNTIME", archives.join(separator)).get()
	return 0
}

// Configures and builds the counting runtime; nonzero when a step fails.
// ms: allow_effect std.console.write
// ms: allow_effect std.process.run
fn build_stats() Int {
	for step in [
		["--preset", "stats"],
		["--build", "--preset", "stats", "--target", "stats-runtime"]
	] {
		out := run("cmake", step).wait()
		if out.is_ok() and out.get().exit_code == 0 { continue }

		note("cmake " + step.join(" ") + " failed")
		if out.is_ok() {
			note(
				(out.get().stderr.decode_utf8() or "") + (
					out.get().stdout.decode_utf8() or ""
				)
			)
		}
		return 1
	}

	return 0
}

// The runtime archives the stats build names: its own `libms_*` ones, and the ci tree's
// copies of the vendored libraries.
// ms: allow_effect std.fs.read
fn stats_archives(root, stats, separator &String) List[String] {
	paths := (
		read_file(f"{stats}/generated/ms_runtime_paths.h").wait().get().decode_utf8()
		or ""
	)
	prefix := "#define MS_BUILD_RUNTIME \""
	var archives = List[String]()

	for line in paths.split("\n") {
		if not line.starts_with(prefix) { continue }

		// Up to the closing quote: a Windows header may end the line with CR LF.
		list := line.slice(prefix.length(), line.last_index_of("\"") or line.length())

		for archive in list.split(separator) {
			slash := archive.last_index_of("/")
			var name_start UInt = 0
			if slash != null { name_start = slash + 1 }

			name := archive.slice(name_start, archive.length())
			ours := name.starts_with("libms_")
			archives.append(
				if ours {
					archive.clone()
				} else {
					archive.replace(stats, f"{root}/.artifacts/build/ci")
				}
			)
		}
	}

	return archives
}

// The ms that runs the programs under test: `MS` (resolved against `root` when
// relative), else the CMake build's ms (`cmake --preset ci`), which the Makefile also
// names.
// ms: allow_effect std.env.read
export fn tool_ms(root &String) String {
	named := env("MS", "")
	if named == "" { return f"{root}/.artifacts/build/ci/src/cli/ms{exe()}" }
	if named.starts_with("/") or named.contains(":") { return named }

	return f"{root}/{named}{exe()}"
}

// `git` for repository tools: `GIT` env var if set, else Git for Windows on Windows
// (the MSYS2 shell PATH omits it), else `git`.
// ms: allow_effect std.env.read
// ms: allow_effect std.process.run
export fn tool_git() String {
	named := env("GIT", "")
	if named != "" { return named }

	if host() == "windows" {
		pf := env("ProgramFiles", "C:\\Program Files")
		win_git := f"{pf}\\Git\\cmd\\git.exe"
		if works(win_git, ["--version"]) { return win_git }
	}

	return "git"
}

// A language-server message: its `Content-Length` header, a blank line, then `body`.
export fn lsp_frame(body &String) String {
	return f"Content-Length: {body.view_bytes().length()}\r\n\r\n{body}"
}

// The JSON bodies of the language-server messages in `output`, in order; a message that
// is not JSON is skipped.
export fn json_frames(output &Bytes) List[JsonValue] {
	var found = List[JsonValue]()
	var at UInt = 0
	total := output.length()
	marker := "\r\n\r\n".to_bytes()

	while at < total {
		rest := output.view(at, total)
		head_end := rest.index_of(marker)
		if head_end == null { break }

		head := rest.view(0, head_end).decode_utf8() or ""
		colon := head.index_of(":") or 0
		length := (
			(head.slice(colon + 1, head.length()).trim().parse_int() or 0).to_uint64()
			or 0
		)
		body_start := at + head_end + 4
		body := output.view(body_start, body_start + length).decode_utf8() or ""
		at = body_start + length

		doc := parse(body)
		if doc.is_ok() { found.append(doc.get().clone()) }
	}

	return found
}

// The logical processors of this host, as a signed count for job arithmetic.
// ms: allow_effect std.system.read
export fn cpu_jobs() Int {
	return system_info().cpu_count.to_int() or 1
}
