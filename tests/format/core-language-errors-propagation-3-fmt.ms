// conform: tags=decimal,formatter,parser,strings,tier-core,try-result
// conform: phase=parse
// conform: origin=documentation/core-language/errors/propagation.md:41
fn discounted_label(price, percent Decimal) Result[String, DiscountError] {
	return ok(label(discount(price, percent)?))
}
// expect-format: unchanged
