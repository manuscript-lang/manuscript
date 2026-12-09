// conform: tags=numbers,types,diagnostics,tier-core
// conform: phase=check
import Decimal from "@std/math/decimal.ms"

fn main() Void {
	fine := 1_000.25d
	huge := 1.0e9999999999d
	long := 1.00000000000000000000000000000000001d
}
// expect-error: MS3070 7:13 Decimal literal is not exact; use at most 34 significant digits and an exponent within -6176..6144
// expect-error: MS3070 8:13 Decimal literal is not exact; use at most 34 significant digits and an exponent within -6176..6144
