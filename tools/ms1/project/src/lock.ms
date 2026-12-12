// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read

// `ms.lock`, the package cache and the content hash of a package. `ms install` is the
// only code that uses the network; everything here reads the lock and the cache, so a
// locked project builds offline.
import (
	HashAlgorithm from "@std/crypto/crypto.ms",
	hex_encode from "@std/data/encoding.ms",
	Version from "@std/data/semver.ms",
	env_vars from "@std/os/env.ms",
	exists, list, read_file, temporary_root from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	expect_equal, expect_true from "@std/test/test.ms",

	version_of_tag from "./semver.ms",
)

// One line of ms.lock.
export type LockEntry {
	// The key: `github.com/acme/wire@v1.4.2`.
	id String
	// The manifest value, `url#tag`.
	spec String
	// The full commit the tag pointed to, 40 lowercase hex digits.
	revision String
	// The hash of the package files, 64 lowercase hex digits.
	sha256 String
}

// 64 MiB, the most a package may hold.
MAX_PACKAGE_BYTES := 67108864

// `github.com/acme/wire` for any spelling of the repository URL: the scheme is dropped,
// the host is lowercase, and a trailing `/` and `.git` are removed. A `file://` URL
// keeps its path as `file/path`.
export fn repo_key(url &String) String {
	var rest = url.clone()
	var local = false
	scheme := url.index_of("://")

	if scheme != null {
		local = url.slice(0, scheme) == "file"
		rest = url.slice(scheme + 3, url.length())
	}

	while rest.ends_with("/") {
		rest = rest.slice(0, rest.length() - 1)
	}
	if rest.ends_with(".git") { rest = rest.slice(0, rest.length() - 4) }

	if local {
		while rest.starts_with("/") {
			rest = rest.slice(1, rest.length())
		}
		return f"file/{rest}"
	}

	slash := rest.index_of("/")
	if slash == null { return rest.lower() }

	return f"{rest.slice(0, slash).lower()}{rest.slice(slash, rest.length())}"
}

// The id of the copy of `url` fetched at `reference`, the tag as the repository spells
// it or the commit: `github.com/acme/wire@v1.4.2`.
export fn copy_id(url, reference &String) String => f"{repo_key(url)}@{reference}"

// The id a `url#reference` spec names; null when it has no `#`.
export fn id_of_spec(spec &String) String? {
	cut := spec.split_once("#")
	if cut == null { return null }

	return copy_id(cut.before, cut.after)
}

// The version a lock entry's tag names, if it is a version tag.
export fn entry_version(entry &LockEntry) Version? {
	cut := entry.spec.split_once("#")
	if cut == null { return null }

	return version_of_tag(cut.after)
}

// Whether `text` is `len` lowercase hexadecimal digits.
export fn is_hex(text &String, len Int) Bool {
	if text.length().to_int_wrapping() != len { return false }

	bytes := text.view_bytes()

	for i in 0..bytes.length().to_int_wrapping() {
		b := bytes.get(i.to_uint64_wrapping()).to_int()
		if not ((b >= 48 and b <= 57) or (b >= 97 and b <= 102)) { return false }
	}

	return true
}

fn quote(text &String) String => f"\"{text}\""

fn has_byte(text, set &String) Bool {
	bytes := text.view_bytes()
	members := set.view_bytes()
	for i in 0..bytes.length().to_int_wrapping() {
		for j in 0..members.length().to_int_wrapping() {
			if bytes.get(i.to_uint64_wrapping()) == members.get(
				j.to_uint64_wrapping()
			) {
				return true
			}
		}
	}
	return false
}

fn has_space_or_control(text &String) Bool {
	bytes := text.view_bytes()

	for i in 0..bytes.length().to_int_wrapping() {
		b := bytes.get(i.to_uint64_wrapping()).to_int()
		if b <= 32 or b == 127 { return true }
	}

	return false
}

// A dependency value is `url#tag`: an `https://` or `file://` URL, never one that
// starts with `-` or names another git transport, and a tag or commit that is not an
// option or a path. Returns the reason it is not.
export fn check_spec(spec &String) String? {
	invalid := f"invalid dependency {quote(spec)}; write \"<git url>#<tag or commit>\", for example \"https://github.com/acme/pg.git#v1.0.0\""
	cut := spec.split_once("#")
	if cut == null { return invalid }

	url := cut.before.clone()
	tag := cut.after.clone()
	if url.is_empty() or tag.is_empty() or has_space_or_control(spec) { return invalid }
	if not url.starts_with("https://") and not url.starts_with("file://") {
		return f"dependency URL {quote(url)} must start with https:// (or file:// for a local repository); other git transports are not supported"
	}
	if (
		tag.starts_with("-") or tag.contains("..") or has_byte(tag, "~^:?*[\\")
		or tag.starts_with("/") or tag.ends_with("/")
	) {
		return f"dependency tag {quote(tag)} is not a plain tag name or full commit"
	}

	return null
}

fn trim_line(text &String) String => text.trim_chars(" \t\r")

fn unquoted(text &String) String => text.trim_chars("\"")

fn clean_key(key &String) Bool {
	if key.is_empty() { return false }

	bytes := key.view_bytes()

	for i in 0..bytes.length().to_int_wrapping() {
		b := bytes.get(i.to_uint64_wrapping()).to_int()
		if b <= 32 or b == 127 { return false }
	}

	return true
}

fn redo(number Int) String => f"ms.lock line {number}"

fn parse_line(number Int, raw &String) LockEntry! {
	again := "delete ms.lock and run ms install to pin again"
	cut := raw.split_once("=")
	if cut == null {
		return error(Error(
			f"{redo(number)} is not `\"@name\" = \"url#tag revision sha256:hash\"`; {again}"
		))
	}

	key := unquoted(trim_line(cut.before))
	words := unquoted(trim_line(cut.after)).fields_by(c => c == " " or c == "\t")
	if not clean_key(key) or words.length() != 3 or not words[2].starts_with(
		"sha256:"
	) {
		return error(Error(
			f"{redo(number)} is not `\"@name\" = \"url#tag revision sha256:hash\"`; {again}"
		))
	}

	hash := words[2].slice(7, words[2].length())
	if not is_hex(words[1], 40) or not is_hex(hash, 64) {
		return error(Error(
			f"{redo(number)} must hold a 40-digit commit and a 64-digit sha256, both lowercase hexadecimal; {again}"
		))
	}

	why := check_spec(words[0])
	if why != null { return error(Error(f"{redo(number)}: {why}")) }

	id := id_of_spec(words[0])
	if id == null or id != key {
		return error(Error(
			f"{redo(number)} is keyed {key}, but its source is {words[0]}; {again}"
		))
	}

	return ok(LockEntry(key, words[0].clone(), words[1].clone(), hash))
}

// Parses `<root>/ms.lock` into entries sorted by id. A missing file is an empty lock.
export fn read_lock(root &String) List[LockEntry]! {
	path := lexical_path(root.clone()).join(["ms.lock"]).text
	var entries = List[LockEntry]()
	if not exists(path.clone()).get_or(false) { return ok(entries) }

	raw := read_file(path.clone()).wait().map_error(
		cause => Error(f"open {path}: cannot read it")
	)?
	var text = raw.decode_utf8() or ""
	if text.starts_with("\u{FEFF}") {
		text = text.slice(3, text.length())
	}

	var number = 0

	for raw_line in text.split("\n") {
		number += 1

		line := trim_line(raw_line)
		if line.is_empty() or line.starts_with("#") { continue }

		entry := parse_line(number, line)?
		if entries.any(known => known.id == entry.id) {
			return error(Error(
				f"{redo(number)} repeats {entry.id}; a merge may have kept both sides, so delete ms.lock and run ms install to pin again"
			))
		}

		entries.append(entry)
	}

	return ok(entries.sorted((a, b) => a.id.compare(b.id)))
}

// The text of ms.lock for entries sorted by id.
export fn lock_text(entries &List[LockEntry]) String {
	var lines = List[String]()
	lines.append(
		"# Written by `ms install`. Commit it: it pins each package to a commit and a content hash.\n"
	)
	for entry in entries {
		lines.append(
			f"\"{entry.id}\" = \"{entry.spec} {entry.revision} sha256:{entry.sha256}\"\n"
		)
	}
	return lines.join("")
}

fn env_text(variables &Map[String, String], name &String) String? {
	value := variables.get(name)
	if value == null or value.is_empty() { return null }

	return value.clone()
}

// The directory holding fetched packages, one subdirectory per content hash.
export fn cache_dir() String {
	variables := env_vars().get_or(Map[String, String]())
	explicit := env_text(variables, "MS_PACKAGE_CACHE")
	if explicit != null { return explicit }

	var base = env_text(variables, "LOCALAPPDATA") or ""
	if base.is_empty() { base = env_text(variables, "XDG_CACHE_HOME") or "" }

	if base.is_empty() {
		home := env_text(variables, "HOME")
		if home != null { base = lexical_path(home.clone()).join([".cache"]).text }
	}

	if base.is_empty() {
		base = temporary_root()
	}
	return lexical_path(base).join(["ms", "packages"]).text
}

// `<cache>/<hash>.index`, where the index of a package is stored beside its directory.
export fn index_path(
	cache, hash &String
) String => f"{lexical_path(cache.clone()).join([hash.clone()]).text}.index"

fn collect(directory, prefix &String, var files &List[String]) Void! {
	entries := list(directory.clone()).map_error(
		cause => Error(f"read directory {directory}: cannot list it")
	)?

	for entry in entries {
		if prefix.is_empty() and entry.name == ".git" { continue }

		relative := f"{prefix}{entry.name}"
		if entry.symlink {
			return error(Error(
				f"package contains the symbolic link {relative}; a package holds regular files only"
			))
		}

		if entry.directory {
			collect(
				lexical_path(directory.clone()).join([entry.name.clone()]).text,
				f"{relative}/", files
			)?
			continue
		}

		files.append(relative)
	}
}

// The index of the files under `directory`, ignoring a top-level `.git`: one line per
// file in byte order of its `/` path, holding the path, a zero byte and the SHA-256 of
// its bytes. Its own SHA-256 is the package hash.
// ms: allow_effect std.fs.read
export fn index_tree(directory &String) String! {
	var files = List[String]()
	collect(directory, "", files)?

	sorted_files := files.sorted((a, b) => a.compare(b))
	var lines = List[String]()
	var total = 0

	for file in sorted_files {
		raw := read_file(lexical_path(directory.clone()).join([file.clone()]).text).wait().map_error(
			cause => Error(f"read {file}: cannot read it")
		)?
		total += raw.length().to_int_wrapping()
		lines.append(
			f"{file}\u{0}{hex_encode(HashAlgorithm.Sha256.digest(raw.clone()))}\n"
		)
		if total > MAX_PACKAGE_BYTES {
			return error(
				Error(
					"package is larger than 64 MiB; a package holds source only"
				)
			)
		}
	}

	return ok(lines.join(""))
}

// The package hash: the SHA-256 of the index, as 64 hexadecimal digits.
export fn hash_index(
	index &String
) String => hex_encode(HashAlgorithm.Sha256.digest(index.to_bytes()))

test "repository keys drop the scheme, lowercase the host and trim the end" {
	expect_equal(repo_key("https://GitHub.com/Acme/wire.git/"), "github.com/Acme/wire")?
	expect_equal(repo_key("file:///tmp/pkgs/wire"), "file/tmp/pkgs/wire")?
	expect_equal(
		copy_id("https://github.com/acme/wire", "v1.4.2"), "github.com/acme/wire@v1.4.2"
	)?
	expect_equal(
		id_of_spec("https://github.com/acme/wire#v1.4.2") or "",
		"github.com/acme/wire@v1.4.2"
	)?
	expect_true(id_of_spec("https://github.com/acme/wire") == null)?
}

test "dependency specs name an https or file repository and a plain tag" {
	expect_true(check_spec("https://github.com/acme/pg.git#v1.0.0") == null)?
	expect_true(check_spec("ssh://github.com/acme/pg#v1") != null)?
	expect_true(check_spec("https://github.com/acme/pg") != null)?
	expect_true(check_spec("https://github.com/acme/pg#-x") != null)?
	expect_true(check_spec("https://github.com/acme/pg#a..b") != null)?
}

test "the lock text reads back as the same entries" {
	hash := "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
	commit := "0123456789abcdef0123456789abcdef01234567"
	entry := LockEntry(
		"github.com/acme/wire@v1.4.2", "https://github.com/acme/wire#v1.4.2",
		commit.clone(), hash.clone()
	)
	text := lock_text([entry.clone()])
	expect_true(text.contains(
		f"\"github.com/acme/wire@v1.4.2\" = \"https://github.com/acme/wire#v1.4.2 {commit} sha256:{hash}\""
	))?

	parsed := parse_line(2, text.split("\n")[1].clone())?
	expect_equal(parsed.id, entry.id)?
	expect_equal(parsed.revision, commit)?
	expect_equal(parsed.sha256, hash)?
	expect_true(parse_line(1, "garbage").is_error())?
}

test "the hash of an index is its sha256 in hex" {
	expect_equal(
		hash_index(""),
		"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"
	)?
}
