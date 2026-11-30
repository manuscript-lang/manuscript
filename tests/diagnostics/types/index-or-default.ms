// conform: tags=diagnostics
// conform: phase=check
fn main() Void {
	counts := {"a": 1}
	print(counts["b"] or 0)
	xs := [1, 2]
	print(xs[5] or 0)
}
// expect-error: MS3000 5:23 logical operands require Bool, found Int and Int; `m[key]` faults on a missing key: write `m.get_or(key, default)` for a fallback
// expect-error: MS3000 7:17 logical operands require Bool, found Int and Int; `xs[i]` faults out of range: write `xs.get_or(i, default)` for a fallback
