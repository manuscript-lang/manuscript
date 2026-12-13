/*
Lexical path text: no function here touches the filesystem.

`path(text)` reads text under the running host's rules: backslash and drive roots on Windows, slash elsewhere. `posix(text)` and `windows(text)` fix one dialect, so a program can handle either spelling on any host. A `Path` carries its text and rules; methods return paths, so calls chain.

<!-- manuscript-example: {"mode":"fragment","given":[]} -->
```manuscript
import path from "@std/os/path.ms"

config := path("/etc").join(["app", "main.toml"])
print(config.basename())
print(config.dirname().text)
```
*/
import (
	Bytes from "@std/bytes.ms",

	bytes_basename, bytes_clean, bytes_dirname, bytes_is_absolute, bytes_join,
	bytes_relative, parse_prefix, same_element from "@std/internal/path/core.ms",
	CompiledGlob, compile_glob_raw, match_glob_raw from "@std/internal/path/glob.ms",
	path_host_windows from "@std/internal/path/host.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
	has_nul from "@std/internal/text/ascii.ms",
)

// A lexical path: its text and the rules that read it, POSIX or Windows. Build one with
// `path`, `posix` or `windows`; every method is lexical and never touches the filesystem.
// Methods that name a path return a `Path`, so calls chain; read `.text` to hand it to
// the filesystem.
export type Path {
	// The path as written.
	text String
	// Whether the Windows rules read this path (`true`) or the POSIX rules (`false`).
	windows Bool
}

// Returns the path text, so a `Path` is accepted where a `PathLike` is, such as
// `read_file(config)`.
fn hold Path.path_text() &String {
	return self.text
}

// Returns the last component after ignoring trailing separators. A path with no
// component, such as a root, returns itself; an empty path returns `.`.
fn Path.basename() String {
	return text_of(bytes_basename(self.windows, self.text.view_bytes()))
}

// Returns the root prefix: `/` for POSIX, and a drive, UNC or slash root for Windows;
// empty text for a relative path.
fn Path.root() String {
	span := parse_prefix(self.text.view_bytes(), self.windows)
	return self.text.view(0, span.body).clone()
}

// Returns the final component without its extension.
fn Path.stem() String {
	name := self.name()
	dot := dot_at(name)
	if dot == null { return name }

	return name.view(0, dot).clone()
}

// Replaces the final extension, or adds one when absent.
fn Path.with_extension(extension &String) Path {
	name := self.name()
	if name.is_empty() or name == ".." { return Path(self.text.clone(), self.windows) }

	dot := if extension.is_empty() or extension.starts_with(".") { "" } else { "." }
	stem := self.stem()
	parent := bytes_dirname(self.windows, self.text.view_bytes())
	joined := bytes_join(self.windows, parent, f"{stem}{dot}{extension}".view_bytes())
	return Path(native(self.windows, text_of(joined)), self.windows)
}

// Returns the basename with `suffix` removed when it matches exactly. It is not an
// extension stripper: a suffix equal to the whole basename is not removed.
fn Path.basename_without(suffix &String) String {
	name := self.name()
	if suffix.is_empty() or suffix == name { return name }

	stripped := name.cut_suffix(suffix)
	if stripped == null { return name }

	return stripped.clone()
}

// Returns the directory component.
fn Path.dirname() Path {
	return self.rebuilt(bytes_dirname(self.windows, self.text.view_bytes()))
}

// Returns the final dot extension, or empty text for extensionless names and simple
// dotfiles.
fn Path.extension() String {
	name := self.name()
	dot := dot_at(name)
	if dot == null { return "" }

	return name.view(dot, name.length()).clone()
}

// Tests absolute-root syntax: a Windows path needs a drive or UNC prefix, so `\dir` and
// `C:dir` are not absolute.
fn Path.is_absolute() Bool {
	return bytes_is_absolute(self.windows, self.text.view_bytes())
}

// Appends `parts` in order and cleans the result. A part that is absolute replaces
// everything before it; empty parts are skipped.
fn Path.join(parts &List[String]) Path {
	var joined = self.text.view_bytes().clone()
	for part in parts { joined = bytes_join(self.windows, joined, part.view_bytes()) }
	return self.rebuilt(bytes_clean(self.windows, joined))
}

// Cleans repeated separators and dot segments lexically, and drops a trailing
// separator; it does not resolve symlinks.
fn Path.normalize() Path {
	return self.rebuilt(bytes_clean(self.windows, self.text.view_bytes()))
}

// Computes the lexical relative path from this path to `target`, both absolute. Paths
// with different roots, such as Windows drives, return `target` cleaned. A relative
// path or a NUL byte returns EINVAL.
fn Path.relative(target &Path) Path! {
	if not self.is_absolute() or not target.is_absolute() {
		return error(invalid_input())
	}
	if has_nul(self.text) or has_nul(target.text) { return error(invalid_input()) }

	base := bytes_clean(self.windows, self.text.view_bytes())
	goal := bytes_clean(self.windows, target.text.view_bytes())
	base_root := base.view(0, parse_prefix(base, self.windows).length)
	goal_root := goal.view(0, parse_prefix(goal, self.windows).length)
	if not same_element(self.windows, base_root, goal_root) {
		return ok(self.rebuilt(goal))
	}

	return ok(self.rebuilt(bytes_relative(self.windows, base, goal)))
}

// Resolves `parts` against this absolute path, without consulting the process working
// directory. A relative path or a NUL byte returns EINVAL.
fn Path.resolve(parts &List[String]) Path! {
	if not self.is_absolute() or has_nul(self.text) { return error(invalid_input()) }
	if parts.any(part => has_nul(part)) { return error(invalid_input()) }

	return ok(self.join(parts))
}

// Returns slash for POSIX or backslash for Windows path components.
fn Path.separator() String {
	return if self.windows { "\\" } else { "/" }
}

// Returns colon for POSIX or semicolon for Windows path-list entries.
fn Path.delimiter() String {
	return if self.windows { ";" } else { ":" }
}

// Returns a Windows namespaced absolute path when applicable; POSIX paths are
// unchanged.
fn Path.to_namespaced_path() Path {
	if not self.windows or not self.is_absolute() {
		return Path(self.text.clone(), true)
	}
	if self.text.starts_with("\\\\?\\") or self.text.starts_with("\\\\.\\") {
		return Path(self.text.clone(), true)
	}

	cleaned := self.normalize().text
	if cleaned.starts_with("\\\\") {
		return Path(f"\\\\?\\UNC\\{cleaned.view(2, cleaned.length())}", true)
	}

	return Path(f"\\\\?\\{cleaned}", true)
}

// Tests this lexical path against the supported glob syntax; malformed patterns return
// EINVAL.
fn Path.matches_glob(pattern &String) Bool! {
	return glob_in(self.windows, self.text, pattern)
}

// Compiles a glob pattern once for matching many paths under these rules; malformed
// patterns return EINVAL.
fn Path.compile_glob(pattern &String) Glob! {
	return ok(Glob(compiled: compile_glob_raw(self.windows, pattern)?))
}

// The final component, empty for a path that has none (a root or no elements).
fn Path.name() String {
	bytes := self.text.view_bytes()
	clean := bytes_clean(self.windows, bytes)
	if clean == bytes_dirname(self.windows, bytes) { return "" }

	return text_of(bytes_basename(self.windows, bytes))
}

// The path of `raw` under this path's rules, with the dialect's separators.
fn Path.rebuilt(raw &Bytes) Path {
	return Path(native(self.windows, text_of(raw)), self.windows)
}

// Where the extension dot sits in `name`: its last dot, unless that is the first byte
// or the name is `..`.
fn dot_at(name &String) UInt? {
	dot := name.last_index_of(".")
	if dot == null or dot == 0 or name == ".." { return null }

	return dot
}

// Bytes taken from a `Path` are valid UTF-8 split at ASCII separators.
fn text_of(data &Bytes) String {
	return data.decode_utf8() or ""
}

// The text with `/` written as the dialect's separator.
fn native(windows Bool, text &String) String {
	if windows { return text.replace("/", "\\") }
	return text.clone()
}

fn glob_in(windows Bool, path, pattern &String) Bool! {
	compiled := compile_glob_raw(windows, pattern)?
	return match_glob_raw(compiled, path)
}

// Returns `text` as a path under the running host's rules: backslash and drive roots on
// Windows, slash elsewhere.
export fn path(text &String) Path {
	return Path(text.clone(), path_host_windows())
}

// Returns `text` as a path under POSIX rules, on any host.
export fn posix(text &String) Path {
	return Path(text.clone(), false)
}

// Returns `text` as a path under Windows rules, on any host.
export fn windows(text &String) Path {
	return Path(text.clone(), true)
}

// A compiled glob pattern that can be reused across paths. It matches `*`, `?`, `[...]`
// classes, `{a,b}` and `{1..3}` braces, `@(..)`, `+(..)`, `?(..)`, `!(..)` and `*(..)`
// groups, and `**` segments, as `Path.matches_glob` does.
export opaque type Glob {
	// The compiled pattern representation evaluated on each `matches` call.
	compiled CompiledGlob
}

// Tests one lexical path against the compiled pattern; a path with a NUL byte returns
// EINVAL.
fn Glob.matches(path &String) Bool! {
	return match_glob_raw(self.compiled, path)
}
