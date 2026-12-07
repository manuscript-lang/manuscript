// ms: allow_effect std.fs.read
// ms: allow_effect std.process.run

// The checks on a downloaded package: every name must be creatable on Windows and
// macOS, and the manifest must describe a source-only library
// (src/cli/package_validate.c).
import (
	exists, list from "@std/os/fs.ms",
	join from "@std/os/path.ms",

	git_run from "./package_git.ms",
	read_manifest from "@project/package_manifest.ms",
)

RESERVED := [
	"con", "prn", "aux", "nul", "com1", "com2", "com3", "com4", "com5", "com6", "com7",
	"com8", "com9", "lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8",
	"lpt9"
]

fn is_reserved(name String) Bool {
	stem := name.split_once(".")
	if stem == null { return RESERVED.contains(name.lower()) }

	return RESERVED.contains(stem.before.lower())
}

fn has_bad_character(name String) Bool {
	return name.chars().any(
		c => c.scalar_at(0) < 32 or c.scalar_at(
			0
		) == 127 or "<>:\"\\|?*".contains(c)
	)
}

// Whether Windows can create a file or directory called `name`.
fn portable_name(name String) Bool {
	if name.ends_with(
		"."
	) or name.ends_with(
		" "
	) { return false }
	return not has_bad_character(name) and not is_reserved(name)
}

// The first component of `path` Windows cannot create, or null.
fn unportable_part(path String) String? {
	parts := path.split("/")
	bad := parts.find(part => not portable_name(part))
	if bad == null { return null }

	return bad.clone()
}

// The path of one `ls-files --stage` entry (`meta\tpath`) after the checks that need
// one entry only; the error names the first problem.
fn check_entry(key, entry String) String! {
	cut := entry.split_once("\t")
	if cut == null { return ok("") }
	if cut.before.starts_with("120000 ") {
		return error(
			Error(
				f"package {key}: package contains the symbolic link {cut.after}; a package holds regular files only"
			)
		)
	}

	part := unportable_part(cut.after)
	if part != null {
		return error(
			Error(
				f"package {key}: {cut.after} has the name \"{part}\", which Windows cannot create; rename it"
			)
		)
	}

	return ok(cut.after.clone())
}

// Rejects what Windows or macOS cannot create from git's index of the checkout in
// `directory`: unportable names, symbolic links, and paths that differ only by case.
export fn reject_unportable(key, directory, protocols String) Void! {
	listing := git_run(directory, protocols, ["ls-files", "-z", "--stage"])?
	var seen = Map[String, String]()

	for entry in listing.split("\u{0}") {
		path := check_entry(key, entry)?
		if path.is_empty() { continue }

		lowered := path.lower()
		earlier := seen.get(lowered)
		if earlier != null {
			return error(
				Error(
					f"package {key}: {earlier} and {path} differ only by letter case, so one overwrites the other on macOS and Windows; rename one"
				)
			)
		}

		seen.add(lowered, path)
	}
}

fn check_top_level(key, directory String) Void! {
	entries := list(directory.clone()).map_error(
		cause => Error(
			f"cannot read directory {directory}; check that it exists and is readable"
		)
	)?
	reserved := entries.find(entry => entry.name.starts_with("@"))
	if reserved != null {
		return error(
			Error(
				f"package {key} has a top-level \"{reserved.name}\"; rename it, names starting with @ are reserved for packages"
			)
		)
	}
}

// Checks the downloaded package in `directory`: a manifest at the root with no entry
// and no
// `[embed]`, and no top-level name starting with `@`.
export fn validate_package(key, directory String) Void! {
	manifest_path := join([directory.clone(), "ms.toml"])
	present := exists(manifest_path.clone()).get_or(false)
	if not present {
		return error(Error(f"package {key} has no ms.toml at its root"))
	}

	manifest := read_manifest(manifest_path).map_error(
		cause => Error(
			f"package {key}: {cause.message.replace(f"{directory}/", "")}"
		)
	)?
	if not manifest.entry.is_empty() {
		return error(
			Error(
				f"package {key} has an entry; a package is a library, so remove entry"
			)
		)
	}
	if not manifest.embeds.is_empty() {
		return error(
			Error(
				f"package {key} declares [embed]; a package holds source only"
			)
		)
	}

	return check_top_level(key, directory)
}
