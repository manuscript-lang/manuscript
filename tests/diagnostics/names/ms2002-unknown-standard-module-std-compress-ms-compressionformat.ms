// conform: tags=diagnostics
// conform: phase=check
import CompressionFormat from "@std/compress.ms"

fn wrong() Void {
	format := CompressionFormat.GZip
}
// expect-error: MS2002 3:8-3:25 unknown standard module @std/compress.ms; CompressionFormat is exported by "@std/io/archive.ms"
// expect-fix: 3:31-3:49 "\"@std/io/archive.ms\""
// expect-error: MS2001 6:15 unknown binding CompressionFormat; import CompressionFormat from "@std/io/archive.ms"
// expect-fix: 1:1-1:1 "import CompressionFormat from \"@std/io/archive.ms\"\n"
