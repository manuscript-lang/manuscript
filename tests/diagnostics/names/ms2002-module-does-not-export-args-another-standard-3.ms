// conform: tags=diagnostics
// conform: phase=check
import (
	stderr, stdout from "@std/io/io.ms",
	args from "@std/os/env.ms",
)

export fn main() Int {
	args := args()

	if args.length() > 0 and args[0] == "binary" {
		_raw := stdout().write_bytes(
			data: "x".to_bytes().with_value(index: 0, value: 255)
		)
		return 0
	}

	_out := stdout().write(data: "stdout\n")
	_err := stderr().write(data: "stderr\n")
	var index = 0

	while index < args.length() {
		_arg := stdout().write(data: f"arg={args[index]}\n")
		index += 1
	}

	if args.length() > 0 and args[0] == "fail" {
		return 23
	}

	return 0
}
// expect-error: MS2002 5:5-5:9 module does not export args; another standard module exports it, so replace this import with: import args from "@std/os/process.ms"
// expect-error: MS2001 9:13 unknown binding args; add: import args from "@std/os/process.ms"
// expect-fix: 1:1-1:1 "import args from \"@std/os/process.ms\"\n"
// expect-error: MS2001 12:26 unknown or ambiguous member write_bytes on WriteStream[String]; available: close, end, flush, sink, write
// expect-error: MS3003 18:22 missing argument value: String in call to write; add 'value: <String>'
// expect-error: MS3004 18:28 unknown argument data; parameters of write: value
// expect-error: MS3003 19:22 missing argument value: String in call to write; add 'value: <String>'
// expect-error: MS3004 19:28 unknown argument data; parameters of write: value
// expect-error: MS3003 23:26 missing argument value: String in call to write; add 'value: <String>'
// expect-error: MS3004 23:32 unknown argument data; parameters of write: value
