// conform: tags=diagnostics
// conform: phase=check
import ReadStream, read_line from "@std/io/io.ms"

fn probe(input &ReadStream) Bool {
	next := read_line
	if line := next(input) {
		return line.is_some()
	}

	return false
}
// expect-error: MS2002 3:20-3:29 module does not export read_line; run 'ms search read_line' to find it
// expect-error: MS3000 5:17 ReadStream requires 1 type arguments, found 0; write ReadStream[T1]
// expect-error: MS2001 6:13 unknown binding read_line; run 'ms search read_line' to look up stdlib or project symbols
