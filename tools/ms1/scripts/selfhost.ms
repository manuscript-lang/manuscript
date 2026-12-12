// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// The self-hosted compiler's build tree, shared by `ms run tools/ms1/scripts/ms1.ms`,
// `tools/ms1/scripts/bootstrap.ms` and tools/ms1/scripts/selfhost-check.ms (run them by hand with `ms run`). The distribution archive of the C ms
// (`cmake --build --preset ci --target dist`) is unpacked into PREFIX, and the
// compilers are built into PREFIX/bin beside it, so each finds the runtime archives,
// the LLVM and Cranelift libraries and lld under PREFIX/lib/ms without environment
// variables (tools/ms1/cli/src/layout.ms). ms1 is built by the archive's C `ms`;
// ms1 builds ms2.
import (
	ArchiveEntry,
	ArchiveFormat,
	CompressionFormat,
	decompress,
	unpack from "@std/io/archive.ms",
	chmod, create_directory, exists, list, read_file, write_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",

	exe, file_sha256, note, run_program from "./lib.ms",
)

// Where the distribution archive is unpacked: the prefix tools/ms1/scripts/bootstrap.ms
// and ms1's layout search already know.
export fn prefix(root &String) String {
	return f"{root}/.artifacts/bootstrap/ms"
}

// The first file whose name starts with `manuscript-` and ends with `.tar.gz` (or
// `.zip`, which Windows packages) in `dir`.
fn archive_in(dir &String) String? {
	listing := list(dir.clone())
	if listing.is_error() { return null }

	for entry in listing.get() {
		name := entry.name
		if not name.starts_with("manuscript-") { continue }
		if name.ends_with(".tar.gz") or name.ends_with(".zip") {
			return lexical_path(dir.clone()).join([name.clone()]).text
		}
	}

	return null
}

// The entries of the distribution archive at `archive`.
fn archive_entries(archive &String) List[ArchiveEntry]! {
	data := read_file(archive.clone()).wait()?
	if archive.ends_with(".zip") { return unpack(data, ArchiveFormat.Zip) }

	return unpack(decompress(data, CompressionFormat.Gzip)?, ArchiveFormat.Tar)
}

// Unpacks the distribution archive into `dist`, dropping the leading directory of every
// path (`--strip-components=1`), and marks the tools executable.
fn unpack_dist(archive, dist &String) Void! {
	for entry in archive_entries(archive.clone())? {
		slash := entry.path.index_of("/")
		if slash == null { continue }

		rel := entry.path.slice(slash + 1, entry.path.length())
		if rel.is_empty() { continue }

		target := lexical_path(dist.clone()).join([rel.clone()]).text

		if entry.directory {
			create_directory(target.clone(), recursive: true)?
			continue
		}

		create_directory(lexical_path(target.clone()).dirname().text, recursive: true)?
		write_file(target.clone(), entry.data, replace: true).wait()?
		if rel.starts_with("bin/") or rel.starts_with("lib/ms/bin/") {
			chmod(target.clone(), 0x1ED)?
		}
	}
}

// Unpacks the newest distribution archive into `prefix(root)` unless that archive is
// already there (the digest in PREFIX/.archive-sha256 says which one is). Returns
// false after saying why it could not.
fn unpack_current(root &String) Bool {
	dist := prefix(root)
	archive := archive_in(f"{root}/.artifacts/build/ci/dist")

	if archive == null {
		note(
			"no distribution archive: run `cmake --build --preset ci --target dist` first"
		)
		return false
	}

	stamp := f"{dist}/.archive-sha256"
	digest := file_sha256(archive.clone())
	have := (read_file(stamp.clone()).wait().get_or("".to_bytes()).decode_utf8() or "")
	if have.trim() == digest and exists(f"{dist}/bin/ms{exe()}").get_or(false) {
		return true
	}

	unpacked := unpack_dist(archive.clone(), dist.clone())

	if unpacked.is_error() {
		note(f"cannot unpack {archive}")
		return false
	}

	void write_file(stamp, f"{digest}\n", replace: true).wait().get()
	return true
}

// Builds the compiler sources in `root`'s `tools/ms1/cli` with `compiler` into
// `output`. The C shims are linked in because ms1 calls LLVM and Cranelift through
// them.
fn build_with(root, compiler, output &String) Int {
	return run_program(
		compiler,
		[
			"build", "tools/ms1/cli/ms.toml", "-o", output.clone(), "--build-type",
			"Release", "--link",
			f"{root}/.artifacts/build/ci/src/compiler/llvm/libms_llvm_shim.a", "--link",
			f"{root}/.artifacts/build/ci/src/compiler/emit_cl/libms_cranelift_shim.a"
		],
	)
}

// Unpacks the distribution archive and builds ms1 with its C `ms` into PREFIX/bin,
// beside the runtime, LLVM, Cranelift and lld it links programs with. Returns the path
// of ms1, or an empty string after saying why it could not.
export fn build_ms1(root &String) String {
	if not unpack_current(root) { return "" }

	ms1 := f"{prefix(root)}/bin/ms1{exe()}"
	if build_with(root, f"{prefix(root)}/bin/ms{exe()}", ms1.clone()) != 0 { return "" }

	return ms1
}

// ms1, then ms2 built by ms1; returns the path of ms2, or an empty string.
export fn build_ms2(root &String) String {
	ms1 := build_ms1(root)
	if ms1.is_empty() { return "" }

	ms2 := f"{prefix(root)}/bin/ms2{exe()}"
	if build_with(root, ms1, ms2) != 0 { return "" }

	return ms2
}
