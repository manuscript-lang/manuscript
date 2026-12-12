// Deterministic diagnostic ordering and deduplication (port of
// src/compiler/check/order.c).
import Diagnostic from "@syntax/span.ms"

fn diag_compare(a, b &Diagnostic) Int {
	by_file := a.span.file.compare(b.span.file)
	if by_file != 0 { return by_file }

	return a.span.start.compare(b.span.start)
}

fn diag_same(a, b &Diagnostic) Bool {
	return (
		a.span.file == b.span.file and a.span.start == b.span.start
		and a.phase == b.phase and a.message == b.message
	)
}

// A diagnostic's place in the list (C: `check/order.c`). What lies outside every body
// (imports, signatures, constants) comes first, by position. Then each body's,
// declaration by declaration, in the order the walk found them; what is found at the
// end of a body (a fallthrough) comes last in its declaration.
type Placed {
	diag Diagnostic
	rank, decl Int
	ends Bool
	order Int
}

fn placed_compare(a, b &Placed) Int {
	by_file := a.diag.span.file.compare(b.diag.span.file)
	if by_file != 0 { return by_file }
	if a.rank != b.rank { return a.rank - b.rank }
	if a.rank == 0 {
		return a.order - b.order
	}
	if a.rank == 2 {
		return a.order - b.order
	}
	if a.decl != b.decl { return a.decl - b.decl }
	if a.ends != b.ends { return if a.ends { 1 } else { -1 } }

	return a.order - b.order
}

// `bodies` holds (file, start, end) of each declaration's body, in declaration order. A
// fallthrough is reported at its function's name, before the body: it belongs to the
// first body that ends after it. Final-stage recursion diagnostics (`MS3040`) are
// listed after bodies in their emission order (C: `MS_STAGE_FINAL` in `check/order.c`).
fn place(diag &Diagnostic, order Int, bodies &List[UInt32]) Placed {
	if diag.code == "MS3040" {
		return Placed(diag.clone(), 2, 0, false, order)
	}
	if diag.code == "MS3070" and diag.message.starts_with("a constant takes") {
		return Placed(diag.clone(), 0, 0, false, order)
	}

	ends := (diag.message.starts_with("reachable fallthrough") or diag.code == "MS3021")
	var at = 0
	var decl = 0

	while at + 2 < bodies.length().to_int_wrapping() {
		if (
			bodies[at] == diag.span.file and diag.span.start <= bodies[at + 2]
			and (diag.span.start >= bodies[at + 1] or ends)
		) {
			is_end := (
				diag.message.starts_with("reachable fallthrough")
				or (diag.code == "MS3021" and diag.span.start < bodies[at + 1])
			)
			return Placed(diag.clone(), 1, decl, is_end, order)
		}

		at += 3
		decl += 1
	}

	return Placed(diag.clone(), 0, 0, false, order)
}

// Sorts diagnostics stably (see `Placed`) and removes exact duplicates.
export fn order_diagnostics(
	var diags &List[Diagnostic], bodies &List[UInt32] = []
) Void {
	n := diags.length()
	if n <= 1 { return }

	var placed = (0..n).map(k => place(diags[k], k.to_int_wrapping(), bodies))
	placed.sort(placed_compare)

	var kept = List[Diagnostic]()

	for entry in placed {
		cur := entry.diag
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
