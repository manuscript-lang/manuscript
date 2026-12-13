// conform: tags=closures,diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=documentation/core-language/basics/grammar.md:64
fn example() Int {
	return apply(value: 3, transform: (fn(value Int) Int => return value - 1))
}
// expect-error: MS2001 5:12 unknown binding apply; run 'ms search apply' to look up stdlib or project symbols
