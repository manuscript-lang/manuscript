// conform: tags=decimal,diagnostics,formatter,modules,optional,stdlib-errors,tier-stdlib,try-result
// conform: phase=check,parse
// conform: origin=documentation/core-language/errors/results.md:75

fn successful_price(outcome &Decimal!) Decimal? {
	return outcome.to_optional()
}
// expect-error: MS2001 5:30 unknown type Decimal; add: import Decimal from "@std/math/decimal.ms"
// expect-fix: 5:1-5:1 "import Decimal from \"@std/math/decimal.ms\"\n"
// expect-error: MS2001 5:40 unknown type Decimal; add: import Decimal from "@std/math/decimal.ms"
// expect-fix: 5:1-5:1 "import Decimal from \"@std/math/decimal.ms\"\n"
