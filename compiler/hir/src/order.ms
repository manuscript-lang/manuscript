// Deterministic diagnostic ordering and deduplication (port of
// src/compiler/check/order.c).
import Diagnostic from "@syntax/span.ms"

fn diag_compare(a, b Diagnostic) Int {
	by_file := a.span.file.compare(b.span.file)
	if by_file != 0 { return by_file }

	return a.span.start.compare(b.span.start)
}

fn diag_same(a, b Diagnostic) Bool {
	return (
		a.span.file == b.span.file
		and a.span.start == b.span.start
		and a.phase == b.phase
		and a.message == b.message
	)
}

// Sorts diagnostics stably by (module/file, byte offset) and removes exact duplicates.
export fn order_diagnostics(var diags List[Diagnostic]) Void {
	n := diags.length()
	if n <= 1 { return }

	// The sort is stable, so identical positions keep their emission order.
	diags.sort(diag_compare)

	var kept = List[Diagnostic]()

	for cur in diags {
		var dup = false

		for prev in kept {
			if diag_same(prev, cur) {
				dup = true
				break
			}
		}

		if not dup { kept.append(cur.clone()) }
	}

	diags = kept
}
