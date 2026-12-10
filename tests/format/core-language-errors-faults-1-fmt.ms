// conform: tags=control-flow,decimal,faults,formatter,modules,parser,stdlib-faults,tier-stdlib
// conform: phase=parse
// conform: origin=documentation/core-language/errors/faults.md:14
import panic from "@std/core.ms"

fn discount_validated(price &Decimal, percent &Decimal) Decimal {
	if price <= 0d {
		return panic("Price must be positive")
	}
	if percent <= 0d or percent >= 100d {
		return panic("Percent must be positive and below 100")
	}

	return price * (1d - percent / 100d)
}
// expect-format: rewritten
// expect-formatted: import panic from "@std/core.ms"
// expect-formatted:
// expect-formatted: fn discount_validated(price, percent &Decimal) Decimal {
// expect-formatted: \tif price <= 0d {
// expect-formatted: \t\treturn panic("Price must be positive")
// expect-formatted: \t}
// expect-formatted: \tif percent <= 0d or percent >= 100d {
// expect-formatted: \t\treturn panic("Percent must be positive and below 100")
// expect-formatted: \t}
// expect-formatted:
// expect-formatted: \treturn price * (1d - percent / 100d)
// expect-formatted: }
