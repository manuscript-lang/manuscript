// ms: allow_effect std.env.read
// ms: allow_effect std.env.write
// ms: allow_effect std.fs.read
// ms: allow_effect std.process.read

// Where ms1 finds the files it links programs with, as an installed `ms` does
// (src/cli/install_layout.h): under
// `<prefix>/lib/ms` for an executable at `<prefix>/bin/ms1`, else under `.artifacts/bootstrap/ms/lib/ms` found by
// walking up from the executable or the working directory. Every path is absolute, so
// the result does not depend on the working directory. The environment variables
// MS_LLVM, MS_CRANELIFT, MS_LLD and MS_RUNTIME_DIR override each file.
import (
	environment, set_environment from "@std/os/env.ms",
	canonicalize, exists from "@std/os/fs.ms",
	dirname, join from "@std/os/path.ms",
	process_info from "@std/os/process.ms",
	Os, os from "@std/os/system.ms",
)

export type Layout {
	// The shared LLVM and Cranelift libraries, the linker (unused while `clang` links)
	// and the runtime archives directory.
	llvm, cranelift, lld, runtime String
}

fn present(path String) Bool {
	return exists(path).get_or(false)
}

// `<start>/<relative>` or the same below the nearest ancestor of `start` that holds it; null when none does.
fn upward(start, relative String) String? {
	var dir = canonicalize(start).get_or(start.clone())

	for _step in 0..32 {
		candidate := join([dir.clone(), relative.clone()])
		if present(join([candidate.clone(), "runtime", "archives"])) { return candidate }

		parent := dirname(dir)
		if parent == dir or parent.is_empty() { return null }

		dir = parent
	}

	return null
}

// The `lib/ms` directory holding the runtime: the executable's install prefix first,
// then the bootstrap tree.
fn install_root() String? {
	info := process_info()

	if info.is_ok() {
		bin := dirname(info.get().executable)
		installed := join([dirname(bin), "lib", "ms"])
		if present(join([installed.clone(), "runtime", "archives"])) { return installed }

		found := upward(bin, ".artifacts/bootstrap/ms/lib/ms")
		if found != null { return found }
	}

	return upward(".", ".artifacts/bootstrap/ms/lib/ms")
}

fn shared_library(root, stem String) String {
	if os() == Os.Windows { return join([root.clone(), "bin", f"{stem}.dll"]) }
	if os() == Os.Macos { return join([root.clone(), "lib", f"lib{stem}.dylib"]) }

	return join([root.clone(), "lib", f"lib{stem}.so"])
}

fn choose(variable, fallback String) String {
	found := environment().get_or(Map[String, String]()).get(variable)
	if found != null { return found.clone() }

	return fallback.clone()
}

export fn discover() Layout {
	root := install_root() or ""
	has := not root.is_empty()
	return Layout(
		llvm: choose(
			"MS_LLVM",
			if has { shared_library(root, "LLVM") } else { "" },
		),
		cranelift: choose(
			"MS_CRANELIFT",
			if has { shared_library(root, "cranelift") } else { "" },
		),
		lld: choose(
			"MS_LLD",
			if has { join([root.clone(), "bin", "lld"]) } else { "" },
		),
		runtime: choose(
			"MS_RUNTIME_DIR",
			if has { join([root.clone(), "runtime"]) } else { "" },
		),
	)
}

// Points the standard-library loader at `<prefix>/lib/ms/stdlib` when the package ships
// it and MS_STDLIB_DIR does not already name a directory, as the C `ms` reads the copy
// it embeds. Without an install the loader's upward search runs.
export fn use_installed_stdlib() Void {
	root := install_root() or ""
	if root.is_empty() { return }

	stdlib := join([root.clone(), "stdlib"])
	named := environment().get_or(Map[String, String]()).get("MS_STDLIB_DIR")
	if named != null or not present(join([stdlib.clone(), "bytes.ms"])) { return }

	void set_environment("MS_STDLIB_DIR", stdlib)
}
