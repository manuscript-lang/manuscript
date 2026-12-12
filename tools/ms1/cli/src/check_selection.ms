// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read

// The inputs `ms check --only ...` runs over (parity with src/cli/check_selection.c): a
// file as named, a directory with an ms.toml as its manifest (a workspace root as the
// manifests of its members), and a directory without one as the `.ms` files below it.
// More than one input, or any directory, makes a collection: each input is made
// canonical, listed once, in byte order, and shown relative to the working directory.
import (
	canonicalize, exists, stat from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	working_directory from "@std/os/process.ms",

	display_of, manifests_of from "./fmt_command.ms",
	discover_files from "@project/discover.ms",
)

export type CheckSelection {
	// The files and manifests to check, as written or, in a collection, canonical.
	inputs List[String]
	// A target that names nothing that can be checked, as "<target>: <why>".
	problems List[String]
	// Whether paths are shown relative to the working directory.
	collection Bool
}

fn not_found(target &String) String {
	return f"{target}: file not found: {target}; check the path and run from the directory that contains it"
}

// The input for `path` in a collection, or the problem that it cannot be found.
fn add_input(path, cwd &String, var selection &CheckSelection) Void {
	canonical := canonicalize(path)

	if canonical.is_error() {
		selection.problems.append(not_found(display_of(path, cwd)))
		return
	}

	shown := canonical.get().clone()
	if selection.inputs.contains(shown) { return }

	selection.inputs.append(shown)
}

// The manifests a directory or manifest target stands for: a workspace root names its
// members.
fn add_manifests(
	target &String, directory Bool, cwd &String, var selection &CheckSelection
) Void {
	found := manifests_of(target, directory)

	if found.is_error() {
		selection.problems.append(f"{display_of(target, cwd)}: {found.err().message}")
		return
	}

	for manifest in found.get() { add_input(manifest.manifest_path, cwd, selection) }
}

// The inputs for `targets`.
export fn select_check_inputs(targets &List[String]) CheckSelection {
	cwd := working_directory().get_or("")
	var selection = CheckSelection([], [], targets.length() > 1)

	for target in targets {
		info := stat(target)

		if info.is_error() {
			if selection.collection {
				add_input(target, cwd, selection)
			} else {
				selection.inputs.append(target.clone())
			}

			continue
		}

		if info.get().is_directory() {
			selection.collection = true

			manifest := lexical_path(target.clone()).join(["ms.toml"]).text

			if exists(manifest).get_or(false) {
				add_manifests(target, true, cwd, selection)
				continue
			}

			root := canonicalize(target)

			if root.is_error() {
				selection.problems.append(not_found(display_of(target, cwd)))
				continue
			}

			files := discover_files(root.get(), root.get(), true)

			if files.is_error() {
				(
					selection
					.problems
					.append(
						f"{display_of(target, cwd)}: {files.err().message}"
					)
				)
				continue
			}

			for file in files.get() { add_input(file, cwd, selection) }
			continue
		}

		if target == "ms.toml" or target.ends_with("/ms.toml") {
			members := manifests_of(target, false)

			if members.is_ok() and members.get().length() > 1 {
				selection.collection = true
				add_manifests(target, false, cwd, selection)
				continue
			}
		}

		if selection.collection {
			add_input(target, cwd, selection)
		} else {
			selection.inputs.append(target.clone())
		}
	}

	selection.inputs = selection.inputs.sorted(
		(a, b) => display_of(a, cwd).compare(display_of(b, cwd))
	)
	return selection
}
