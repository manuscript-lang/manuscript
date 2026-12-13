// conform: tags=diagnostics
// conform: phase=check
import (
	Bytes from "@std/bytes.ms",
	CompressionError, CompressionFormat, compress from "@std/compress.ms",
)

fn forward[T](item &T) T => item
// expect-error: MS2002 5:5-5:21 unknown standard module @std/compress.ms
// expect-error: MS2002 5:23-5:40 unknown standard module @std/compress.ms
// expect-error: MS2002 5:42-5:50 unknown standard module @std/compress.ms
