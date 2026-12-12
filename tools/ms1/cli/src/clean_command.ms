// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read

// `ms clean [path] [--user]` and shared cache-root resolution.
import (
	Arg, Command, Flag, FlagKind, command from "@std/cli/command.ms",
	stderr from "@std/io/io.ms",
	env_vars from "@std/os/env.ms",
	canonicalize, exists, remove, stat, temporary_root from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	working_directory from "@std/os/process.ms",
	Os, os from "@std/os/system.ms",

	find_enclosing_manifest, load_manifest from "@project/manifest.ms",
)

type CleanOptions {
	user Bool = false
	path String = ""
}

fn fallback_user_cache() String {
	return lexical_path(temporary_root().get_or(".")).join(["manuscript-cache"]).text
}

// Standalone user cache directory (`MANUSCRIPT_CACHE_DIR`, else host cache dir).
export fn user_cache_dir() String {
	env := env_vars().get_or(Map[String, String]())
	override := env.get("MANUSCRIPT_CACHE_DIR") or ""
	if not override.is_empty() { return override.clone() }

	fam := os()

	if fam == Os.Windows {
		local_app := env.get("LOCALAPPDATA") or ""
		if not local_app.is_empty() {
			return lexical_path(local_app.clone()).join(["manuscript", "cache"]).text
		}

		return fallback_user_cache()
	}

	if fam == Os.Macos {
		home := env.get("HOME") or ""
		if not home.is_empty() {
			return lexical_path(home.clone()).join(
				["Library", "Caches", "manuscript", "cache"]
			).text
		}

		return fallback_user_cache()
	}

	xdg := env.get("XDG_CACHE_HOME") or ""
	if not xdg.is_empty() {
		return lexical_path(xdg.clone()).join(["manuscript", "cache"]).text
	}

	home := env.get("HOME") or ""
	if not home.is_empty() {
		return lexical_path(home.clone()).join([".cache", "manuscript", "cache"]).text
	}

	return fallback_user_cache()
}

fn find_workspace_root(manifest_path &String) String {
	canon := canonicalize(manifest_path).get_or(
		lexical_path(manifest_path).normalize().text
	)
	proj_dir := lexical_path(canon).dirname().text
	var cur = lexical_path(proj_dir).dirname().text

	for _step in 0..32 {
		if cur.is_empty() or cur == proj_dir { break }

		candidate := lexical_path(cur.clone()).join(["ms.toml"]).text

		if exists(candidate).get_or(false) {
			loaded := load_manifest(candidate)

			if not loaded.is_error() {
				m := loaded.get()
				if (
					m.is_workspace
					and m.workspace_members.any(
						member => (
							canonicalize(member).get_or(
								lexical_path(
									member
								).normalize().text
							) == canon
						)
					)
				) {
					return m.root_dir
				}
			}
		}

		parent := lexical_path(cur).dirname().text
		if parent == cur or parent.is_empty() { break }

		cur = parent
	}

	return proj_dir
}

// Resolves `MANUSCRIPT_CACHE_DIR` when set, else `.ms-cache` for the enclosing
// workspace/project, else standalone user cache.
export fn resolve_cache_root(target_path &String) String {
	env := env_vars().get_or(Map[String, String]())
	override := env.get("MANUSCRIPT_CACHE_DIR") or ""
	if not override.is_empty() { return lexical_path(override).normalize().text }

	cwd := working_directory().get_or(".")
	var start = if target_path.is_empty() {
		cwd.clone()
	} else {
		canonicalize(target_path).get_or(target_path.clone())
	}
	info := stat(start)

	if info.is_error() or not info.get().is_directory() {
		parent := lexical_path(start).dirname().text
		start = if parent.is_empty() { cwd.clone() } else { parent }
	}

	manifest := find_enclosing_manifest(start)
	if manifest == null { return user_cache_dir() }

	root := find_workspace_root(manifest)
	return lexical_path(root).join([".ms-cache"]).text
}

fn run_clean(options &CleanOptions) Int {
	if options.user and not options.path.is_empty() {
		void (
			stderr()
			.write(
				"ms clean: --user does not take a target path; remove the path or drop --user\n"
			)
			.get()
		)
		return 2
	}

	if not options.path.is_empty() and not exists(options.path).get_or(false) {
		void stderr().write(f"ms clean: path does not exist: {options.path}\n").get()
		return 1
	}

	root := if options.user {
		user_cache_dir()
	} else {
		resolve_cache_root(options.path)
	}

	if not exists(root).get_or(false) {
		print(f"Cache already clean ({root})")
		return 0
	}

	removed := remove(root, recursive: true)

	if removed.is_error() {
		void stderr().write(f"ms clean: cannot remove cache directory {root}\n").get()
		return 1
	}

	print(f"Cleaned {root}")
	return 0
}

export fn clean_command() Command {
	return command[CleanOptions](
		name: "clean",
		about: "Remove the .ms-cache/ build cache for a workspace, project, or user cache",
		flags: [
			Flag(
				"user", FlagKind.Bool, help: "Remove the standalone user cache"
			)
		],
		args: [Arg(
			"path", required: false, help: "Project directory, ms.toml, or source file"
		)],
		run: o => ok(run_clean(o)),
	)
}
