// ms: allow_effect ffi
// ms: allow_effect std.env.read
// ms: allow_effect std.env.write
// ms: allow_effect std.fs.read

import (
	PathLike from "@std/core.ms",
	parse_dotenv from "@std/data/config.ms",
	access, stat from "@std/os/fs.ms",
	path from "@std/os/path.ms",
	Os, os from "@std/os/system.ms",

	ms_host_home_dir, msstd_process_environment_map from "@std/internal/abi/process.ms",
	fs_read_whole from "@std/internal/fs/fs.ms",
	arguments_from,
	msstd_process_change_directory,
	msstd_process_environment_is_set,
	msstd_process_set_environment,
	msstd_process_working_directory from "@std/internal/process/env.ms",
)

// Returns the startup arguments the host supplied, excluding the executable path.
// Each call returns a new list, so changing it affects neither later calls nor the
// native argv.
// ms: effect std.env.read
export fn arguments() List[String] {
	return arguments_from(1)
}

/*
Finds the executable that running `name` would start, or null.
A name containing a path separator is checked without searching PATH. Otherwise each directory of `PATH` is searched in order, skipping empty entries.
Candidates are tried as given, then on Windows with each `PATHEXT` extension (`.COM;.EXE;.BAT;.CMD` when unset); environment variable names are case-insensitive there.
The result is a regular file the process may execute (any regular file on Windows). It is not made absolute or canonical.
Example: `if path := which("git"): print(path)` prints the executable found on this host.

<!-- manuscript-example: {"mode":"fragment","given":[]} -->
```manuscript
import which from "@std/os/env.ms"

path := which("sh")
if path != null {
    print(path)
}
```
*/
// ms: effect std.env.read
// ms: effect std.fs.read
export fn which(name &String) String? {
	if name == "" { return null }

	windows := os() == Os.Windows
	has_path := name.contains("/") or (windows and name.contains("\\"))
	directories := if has_path { [""] } else { env_list("PATH", windows) }
	extensions := path_extensions(windows)

	for directory in directories {
		if directory == "" and not has_path { continue }

		candidate := if directory == "" {
			name.clone()
		} else {
			path(directory).join([name.clone()]).text.clone()
		}
		found := runnable_candidate(candidate, extensions, windows)
		if found != null { return found }
	}

	return null
}

// The entries of the path-list variable `key` (`:`-separated, `;` on Windows), looked
// up case-insensitively on Windows; empty when it is unset.
fn env_list(key &String, windows Bool) List[String] {
	env := environment()
	if env.is_error() { return [] }

	var found = List[String]()

	for entry in env.get() {
		name := if windows { entry.key.upper() } else { entry.key.clone() }
		if name == key {
			found = entry.value.split(if windows { ";" } else { ":" }).clone()
		}
	}

	return found
}

// The extensions tried after the bare name: none off Windows, else `PATHEXT` or its
// default.
fn path_extensions(windows Bool) List[String] {
	if not windows { return [] }

	listed := env_list("PATHEXT", true)
	if listed.is_empty() { return [".COM", ".EXE", ".BAT", ".CMD"] }

	return listed
}

// `candidate` itself, or with an extension, whichever is runnable; null when none is.
fn runnable_candidate(
	candidate &String, extensions &List[String], windows Bool
) String? {
	if runnable(candidate, windows) { return candidate.clone() }

	for extension in extensions {
		if extension == "" { continue }
		if runnable(f"{candidate}{extension}", windows) {
			return f"{candidate}{extension}"
		}
	}

	return null
}

fn runnable(path &String, windows Bool) Bool {
	info := stat(path)
	if info.is_error() or not info.get().is_file() { return false }
	if windows { return true }

	return access(path, 1).is_ok()
}

// Returns a new map of the process's current environment. An entry whose name or value
// is not valid UTF-8 is left out.
// ms: effect std.env.read
export fn environment() Map[String, String]! {
	return msstd_process_environment_map()
}

// Sets environment variable `name` for this process to `value`, or removes it when
// `value` is null. An empty name, or a name or value with `=` or NUL, returns EINVAL.
// The change is visible to child processes started afterwards.
// ms: effect std.env.write
export fn set_environment(name &String, value &String?) Void! {
	return msstd_process_set_environment(name, value)
}

// Reads `KEY=value` lines from the file at `path` and sets each variable that is not
// already present in the environment. Existing variables keep their values, and a later
// duplicate name in the file replaces the earlier one.
// Blank lines, `#` comments, an `export ` prefix, and single-, double-, or
// backtick-quoted values spanning lines are accepted.
// The whole file is validated first, so a malformed or non-UTF-8 file returns EBADMSG
// and changes nothing. A file larger than `max_bytes` returns EOVERFLOW, and a
// directory returns EINVAL, as for `read_file`.
// ms: effect std.env.write
// ms: effect std.fs.read
export fn load_environment(path &PathLike, max_bytes UInt? = null) Void! {
	data := fs_read_whole(path.path_text(), max_bytes)?
	text := data.decode_utf8()
	if text == null {
		return error(Error("environment: invalid data", kind: "EBADMSG"))
	}

	entries := parse_dotenv(text)?

	for entry in entries {
		if msstd_process_environment_is_set(entry.key) { continue }

		set_environment(entry.key, entry.value)?
	}
}

// Returns the process's current working directory. An OS failure is returned as an
// `Error`.
// ms: effect std.env.read
export fn working_directory() String! {
	return msstd_process_working_directory()
}

// Changes the working directory of the whole process, affecting relative paths
// everywhere. A missing path returns ENOENT, a path containing NUL returns EINVAL, and
// a denied path returns EACCES.
// ms: effect std.env.write
export fn change_directory(path &PathLike) Void! {
	return msstd_process_change_directory(path.path_text())
}

// Returns the current user's home directory path, from the host's environment or
// account database. A path that is not valid UTF-8 returns ENOTSUP.
// ms: effect std.env.read
export fn home_directory() String! {
	return ms_host_home_dir()
}
