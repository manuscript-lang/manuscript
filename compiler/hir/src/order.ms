// Deterministic diagnostic ordering and deduplication (port of
// src/compiler/check/order.c).
import Diagnostic from "@syntax/span.ms"

fn diag_comes_before(a, b Diagnostic) Bool {
	if a.span.file != b.span.file { return a.span.file < b.span.file }
	return a.span.start < b.span.start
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

	// Stable insertion sort preserves relative emission order for identical positions.
	for i in 1..n {
		key := diags[i].clone()
		var j = i - 1

		while j >= 0 and diag_comes_before(key, diags[j]) {
			diags[j + 1] = diags[j].clone()
			j -= 1
		}

		diags[j + 1] = key
	}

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
