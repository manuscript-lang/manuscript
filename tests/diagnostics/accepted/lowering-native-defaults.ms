// conform: tags=closures,diagnostics,lists,modules,optional,stdlib-bytes,stdlib-csv,stdlib-encoding,stdlib-fs,stdlib-process,stdlib-time,strings,tier-io,try-result
// conform: phase=check
// conform: origin=bench/perf/lowering/native-defaults.ms
import (
	Bytes from "@std/bytes.ms",
	Promise from "@std/concurrency/promise.ms",
	Writable from "@std/core.ms",
	CsvOptions from "@std/data/csv.ms",
	base64_encode from "@std/data/encoding.ms",
	write_file from "@std/os/fs.ms",
	CommandOutput, RunOptions, run from "@std/os/process.ms",
	Duration from "@std/time.ms",
)

fn direct_explicit(data &Bytes) String => base64_encode(data, false)

fn direct_omitted(data &Bytes) String => base64_encode(data)

fn bound_explicit(data &Bytes) String {
	encode := base64_encode
	return encode(data, false)
}

fn bound_omitted(data &Bytes) String {
	encode := base64_encode
	return encode(data)
}

fn encode_bind() fn(&Bytes, Bool, Bool) String => base64_encode

fn csv_explicit() CsvOptions => CsvOptions(",", "\n")

fn csv_omitted() CsvOptions => CsvOptions()

fn command_explicit() CommandOutput! {
	return run("", [], RunOptions(input: "".to_bytes())).wait()
}

fn command_omitted() CommandOutput! {
	return run("", []).wait()
}

fn command_bind() fn(&String, &List[String], &RunOptions) Promise[CommandOutput] {
	return run
}

fn filesystem_explicit(data &Bytes) Void! {
	return write_file("", data, false).wait()
}

fn filesystem_omitted(data &Bytes) Void! {
	return write_file("", data).wait()
}

fn filesystem_bind() fn(&String, &Writable, Bool) Promise[Void] {
	return write_file
}
// expect-error: MS3001 56:12 expected fn(&String, &Writable, Bool) Promise[Void], found fn(&PathLike, &Writable, Bool) Promise[Void] (in the return value)
