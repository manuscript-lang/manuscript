// ms: allow_effect std.clock.sleep
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read

// `--watch`: polls a signature of the watched files (size and modification time) every few
// milliseconds, as src/cli/watch.c does, and reruns after each saved change.
import (
	stderr from "@std/io/io.ms",
	stat from "@std/os/fs.ms",
	dirname from "@std/os/path.ms",
	milliseconds, sleep from "@std/time.ms",

	load_project from "@project/loader.ms",
)

// The files a rerun depends on: the input, and every local module with its directory,
// where a new file would appear.
export fn watched_paths(file String) List[String] {
	var paths = [file.clone()]
	graph := load_project(file)
	if graph.is_error() { return paths }

	for module in graph.get().modules {
		if module.is_stdlib { continue }

		paths.append(module.path.clone())
		paths.append(dirname(module.path))
	}

	return paths
}

// What the paths read as now; a path that cannot be read counts as `-`.
export fn watch_signature(paths List[String]) String {
	return paths.map(path => file_state(path)).join("\n")
}

fn file_state(path String) String {
	info := stat(path)
	if info.is_error() { return "-" }

	return f"{info.get().size} {info.get().modified.seconds}.{info.get().modified.nanos}"
}

// Waits until the paths differ from `before`, then until they stop changing.
export fn wait_for_change(paths List[String], before String) Void {
	var seen = before.clone()
	while watch_signature(paths) == seen {
		void sleep(milliseconds(10)).wait()
	}
	settle(paths)
}

fn settle(paths List[String]) Void {
	var seen = watch_signature(paths)
	void sleep(milliseconds(10)).wait()

	while watch_signature(paths) != seen {
		seen = watch_signature(paths)
		void sleep(milliseconds(10)).wait()
	}
}

// Runs `action` for `file`, then again after each saved change; a failing run only
// reports. Ends with the process.
export fn watch_loop(file String, action fn() Void) Void {
	while true {
		paths := watched_paths(file)
		before := watch_signature(paths)
		action()
		void stderr().write("ms: waiting for changes\n").get()
		wait_for_change(paths, before)
	}
}
