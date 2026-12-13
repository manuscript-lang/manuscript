// conform: tags=decimal,diagnostics,strings,tier-core,try-result
// conform: phase=check
// conform: origin=documentation/core-language/errors/propagation.md:41
fn discounted_label(price, percent &Decimal) String! {
	return ok(label(discount(price, percent)?))
}
// expect-error: MS2001 4:37 unknown type Decimal; import Decimal from "@std/math/decimal.ms"
// expect-fix: 1:1-1:1 "import Decimal from \"@std/math/decimal.ms\"\n"
// expect-error: MS2001 5:15 unknown binding label; run 'ms search label' to look up stdlib or project symbols
