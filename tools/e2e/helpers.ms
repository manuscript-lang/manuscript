// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// Shared helpers for the Manuscript E2E verification suite (tools/e2e-check.ms).
import (
	env_vars from "@std/os/env.ms",
	create_directory, exists, read_file, remove, write_file from "@std/os/fs.ms",
	RunOptions, run, which from "@std/os/process.ms",
	seconds from "@std/time.ms",

	exe, host from "../lib.ms",
)

export type CmdResult {
	code Int
	stdout, stderr String
}

export fn path_sep() String {
	if host() == "windows" { return ";" }
	return ":"
}

// Builds a PATH string that includes Homebrew LLVM/lld prefixes on macOS.
export fn tool_path() String {
	all := env_vars().get_or(Map[String, String]())
	var p = (all.get("PATH") or "").clone()
	sep := path_sep()
	for prefix in [
		"/opt/homebrew/opt/llvm/bin", "/usr/local/opt/llvm/bin",
		"/opt/homebrew/opt/lld/bin", "/usr/local/opt/lld/bin"
	] {
		if exists(prefix).get_or(false) { p = f"{prefix}{sep}{p}" }
	}
	return p
}

export fn exec_cmd(
	program &String, argv &List[String], cwd &String, extra_env &Map[String, String],
	timeout_secs Int = 180
) CmdResult! {
	var env_map = extra_env.clone()
	if env_map.get("PATH") == null { env_map.add("PATH", tool_path()) }

	out := run(
		program, argv,
		RunOptions(cwd: cwd.clone(), env: env_map, timeout: seconds(timeout_secs))
	).wait()?
	return ok(CmdResult(
		code: out.exit_code, stdout: (out.stdout.decode_utf8() or "").clone(),
		stderr: (out.stderr.decode_utf8() or "").clone()
	))
}

export fn must_cmd(
	label, program &String, argv &List[String], cwd &String,
	extra_env &Map[String, String]
) CmdResult! {
	r := exec_cmd(program, argv, cwd, extra_env)?
	if r.code != 0 {
		return error(Error(
			f"{label} exited with {r.code}\nstdout:\n{r.stdout}\nstderr:\n{r.stderr}"
		))
	}

	return ok(r)
}

export fn clean_dir(dir &String) Void {
	if exists(dir).get_or(false) { void remove(dir, recursive: true).get() }
	void create_directory(dir, recursive: true).get()
}

export fn write_text(path, content &String) Void {
	void write_file(path, content, replace: true).wait().get()
}

export fn read_text_file(path &String) String! {
	raw := read_file(path).wait()?
	return ok((raw.decode_utf8() or "").clone())
}

export fn normalize_lf(s &String) String {
	return s.replace("\r\n", "\n")
}

export fn expect_has(text, needle, label &String) Void! {
	if not text.contains(needle) {
		return error(Error(f"{label}: expected '{needle}' in:\n{text}"))
	}
}

export fn expect_not_has(text, needle, label &String) Void! {
	if text.contains(needle) {
		return error(Error(f"{label}: unexpected '{needle}' in:\n{text}"))
	}
}

export fn find_cc() String! {
	all := env_vars().get_or(Map[String, String]())
	cc_env := all.get("CC")
	if cc_env != null and cc_env != "" { return ok(cc_env.clone()) }

	for name in ["clang", "cc", "gcc"] {
		found := which(name)
		if found != null { return ok(found.clone()) }
	}

	return error(Error("no C compiler (clang, cc, gcc) found on PATH"))
}

export fn file_uri(path &String) String {
	norm := path.replace("\\", "/")
	if norm.starts_with("/") { return f"file://{norm}" }

	return f"file:///{norm}"
}

export fn bin_name(base &String) String {
	return f"{base}{exe()}"
}
