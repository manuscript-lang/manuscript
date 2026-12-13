// conform: tags=diagnostics,formatter,interfaces,tier-core,try-result
// conform: phase=check,parse
// conform: origin=documentation/core-language/types/contracts.md:10
interface Payments {
	fn charge(amount &Money) Receipt!
}
// expect-error: MS2001 5:23 unknown type Money; run 'ms search Money' to look up standard or project types
// expect-error: MS2001 5:30 unknown type Receipt; run 'ms search Receipt' to look up standard or project types
