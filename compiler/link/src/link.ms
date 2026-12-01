// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// Native object linker for Stage 1a vertical slice.
import (
	Bytes from "@std/bytes.ms",
	remove, write_file from "@std/os/fs.ms",
	run from "@std/os/process.ms",
	Os, os from "@std/os/system.ms",
)

export fn link_objects(
	obj Bytes,
	output,
	lld_path String,
	extra_libs List[String],
) Void! {
	obj_path := f"{output}.o"
	write_file(obj_path, obj, replace: true).wait()?

	_lld := lld_path
	var args = [obj_path.clone(), "-o", output.clone()]
	args.extend(extra_libs)

	cc := if os() == Os.Windows { "clang.exe" } else { "clang" }
	res := run(cc, args).wait()?
	void remove(obj_path)

	if res.exit_code != 0 {
		msg := res.stderr.decode_utf8() or "linker failed"
		return error(Error(f"link failed ({res.exit_code}): {msg}"))
	}
}

export fn link_object(obj Bytes, output, lld_path String) Void! => link_objects(
	obj,
	output,
	lld_path,
	List[String](),
)
