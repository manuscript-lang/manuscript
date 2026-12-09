// conform: tags=alternatives,control-flow,decimal,diagnostics,interfaces,match,records,strings,tier-core,try-result
// conform: phase=check
// conform: origin=documentation/core-language/errors/results.md:14
import Decimal from "@std/math/decimal.ms"

fn discount(price Decimal, percent Decimal) Decimal! {
	if price < 0d {
		return error(Error("price must not be negative", kind: "EINVAL"))
	}
	if percent < 0d or percent > 100d {
		return error(Error("percent must be from 0 to 100", kind: "EINVAL"))
	}

	return ok(price * (1d - percent / 100d))
}
// expect-exit: 0
