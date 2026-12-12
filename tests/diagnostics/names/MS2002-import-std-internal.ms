// conform: tags=modules,diagnostics
// conform: phase=check
import BigInt from "@std/internal/bigint/bigint.ms"

export fn main() Int {
	void BigInt
	return 0
}
// expect-error: MS2002 3:8 @std/internal/bigint/bigint.ms is internal to the standard library and cannot be imported from outside it; import the public module that exports what you need (find it with `ms search`)
// expect-error: MS2001 6:10 unknown binding BigInt; add: import BigInt from "@std/math/math.ms"
// expect-fix: 1:1-1:1 "import BigInt from \"@std/math/math.ms\"\n"
