// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// Native object linker with Manuscript runtime archive support.
import (
	Bytes from "@std/bytes.ms",
	exists, read_file, remove, write_file from "@std/os/fs.ms",
	join from "@std/os/path.ms",
	run from "@std/os/process.ms",
	Os, os from "@std/os/system.ms",
)

// Reads `<runtime_dir>/archives` and returns linker flags for the Manuscript runtime.
export fn runtime_link_args(runtime_dir String) List[String]! {
	manifest := join([runtime_dir.clone(), "archives"])
	if not exists(manifest).get_or(false) {
		return error(Error(f"runtime archives manifest not found: {manifest}"))
	}

	raw := read_file(manifest).wait()?
	text := ok_or(raw.into_string(), Error(f"invalid UTF-8 in {manifest}"))?
	var args = List[String]()
	fam := os()

	if fam == Os.Linux {
		args.append("-no-pie")
		args.append("-Wl,--start-group")
	}

	for line in text.lines() {
		name := line.trim()
		if not name.is_empty() and name != "libms_glibc_compat.a" {
			args.append(join([runtime_dir.clone(), name.clone()]))
		}
	}

	if fam == Os.Linux {
		args.append("-Wl,--end-group")
		args.append("-lpthread")
		args.append("-ldl")
		args.append("-lm")
	} else if fam == Os.Macos {
		args.append("-framework")
		args.append("CoreFoundation")
		args.append("-framework")
		args.append("Security")
	}

	return ok(args)
}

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
