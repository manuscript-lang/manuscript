// conform: tags=diagnostics
// conform: phase=check
import (
	Closeable from "@std/cleanup.ms",
	Queue from "@std/queues.ms",
)

fn invalid() Void { ... }
// expect-error: MS2002 4:5-4:14 unknown standard module @std/cleanup.ms; Closeable is exported by "@std/core.ms"
// expect-fix: 4:20-4:37 "\"@std/core.ms\""
// expect-error: MS2002 5:5-5:10 unknown standard module @std/queues.ms; Queue is exported by "@std/collections/queue.ms"
// expect-fix: 5:16-5:32 "\"@std/collections/queue.ms\""
