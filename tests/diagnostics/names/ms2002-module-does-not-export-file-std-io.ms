// conform: tags=diagnostics
// conform: phase=check
import (
	File from "@std/io/io.ms",
	Connection from "@std/net/net.ms",
)

type Val {
	val Int
}
// expect-error: MS2002 4:5-4:9 module does not export File; run 'ms search File' to find it
