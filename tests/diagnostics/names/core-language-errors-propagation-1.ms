// conform: tags=decimal,diagnostics,interpolation,strings,tier-core,try-result
// conform: phase=check
// conform: origin=documentation/core-language/errors/propagation.md:12
fn discounted_label(price &Decimal, percent &Decimal) String! {
	value := discount(price, percent)?
	return ok(f"Discounted price: {value}")
}
// expect-error: MS2001 4:28 unknown type Decimal; import Decimal from "@std/math/decimal.ms"
// expect-fix: 1:1-1:1 "import Decimal from \"@std/math/decimal.ms\"\n"
// expect-error: MS2001 4:46 unknown type Decimal; import Decimal from "@std/math/decimal.ms"
// expect-fix: 1:1-1:1 "import Decimal from \"@std/math/decimal.ms\"\n"
// expect-error: MS2001 5:14 unknown binding discount; run 'ms search discount' to look up stdlib or project symbols
