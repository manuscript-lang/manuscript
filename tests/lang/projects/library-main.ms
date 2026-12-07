// conform: tags=control-flow,diagnostics,faults,formatter,generics,match,modules,scope-cleanup,stdlib-fs,stdlib-path,stdlib-process,stdlib-random,stdlib-system,stdlib-testing,stdlib-time,strings,tier-io,try-result
// conform: phase=check,parse
// conform: origin=tests/e2e/testdata/projects/library/main.ms
import (
	uuid_v4 from "@std/data/uuid.ms",
	arguments from "@std/os/env.ms",
	OpenMode,
	OpenOptions,
	WatchOptions,
	append_file,
	open,
	read_file,
	remove,
	stat,
	watch,
	write_file from "@std/os/fs.ms",
	posix, windows from "@std/os/path.ms",
	process_info from "@std/os/process.ms",
	memory_usage, system_info from "@std/os/system.ms",
	random_bytes, secure_int from "@std/random.ms",
	expect_equal, expect_false, expect_true from "@std/test/test.ms",
	now, parse_timestamp from "@std/time.ms",
)

fn common_result[T](hold result T!) &T! => result

fn exercise(path String) Void! {
	_written := common_result(
		result: write_file(path: path, data: "hello", replace: false).wait()
	)?
	expect_false(
		not (
			common_result(
				result: read_file(path: path, max_bytes: 5).wait()
			)? == "hello".to_bytes()
		)
	)?

	info := common_result(result: stat(path: path))?
	expect_equal(info.size, 5)?
	expect_true(not info.is_directory())?

	bytes := common_result(result: random_bytes(count: 16))?
	expect_equal(bytes.length(), 16)?

	identifier := common_result(result: uuid_v4())?
	expect_equal(identifier.length(), 36)?

	random := common_result(result: secure_int(min: -2, max_exclusive: 3))?
	expect_true(random >= -2 and random < 3)?

	now := now()
	(expect_equal(common_result(result: parse_timestamp(text: now.to_string()))?, now)?)
	expect_true(system_info().cpu_count > 0)?

	var file = common_result(
		result: open(path, OpenMode.ReadWrite, OpenOptions(permissions: 384))
	)?
	_updated := common_result(result: file.write_at(offset: 0, data: "HELLO"))?
	expect_false(
		not (
			common_result(
				result: file.read_at(offset: 0, max_bytes: 5)
			)? == "HELLO".to_bytes()
		)
	)?

	_synced := common_result(result: file.sync())?
	_resized := common_result(result: file.truncate(size: 3))?
	expect_equal((common_result(result: file.stat())?).size, 3)?
	file.close()?

	var watcher = common_result(
		result: watch(
			path: path,
			recursive: false,
			options: WatchOptions(
				max_entries: 4,
				max_events: 16,
				overflow: "error",
			),
		)
	)?
	_appended := common_result(result: append_file(path: path, data: "!").wait())?
	events := watcher.next()?
	expect_true(events != null)?
	watcher.close()?

	paths := posix()
	expect_false(
		not (
			common_result(
				result: paths.resolve(
					base: "/work",
					parts: ["a", "../b"],
				)
			)? == "/work/b"
		)
	)?

	windows := windows()
	expect_equal(windows.parse("C:/work/file.txt").extension, ".txt")?

	process_info := common_result(result: process_info())?
	expect_true(process_info.pid > 0)?

	memory := common_result(result: memory_usage())?
	expect_true(memory.heap_system > 0)?

	_removed := common_result(result: remove(path: path, recursive: false))?
}

export fn main() Int {
	path := arguments().get_or(index: 0, "")
	if path == "" { return 2 }

	match exercise(path: path) {
		ok(_) => {
			return 0
		}
		error(_) => {
			return 1
		}
	}
}
// expect-exit: 0
