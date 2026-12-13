// conform: tags=diagnostics,formatter,interfaces,tier-core,try-result
// conform: phase=check,parse
// conform: origin=documentation/core-language/types/contracts.md:10
interface Payments {
	fn charge(amount &Money) Receipt!
}
// expect-error: MS2001 5:23 unknown type Money
// expect-error: MS2001 5:30 unknown type Receipt
