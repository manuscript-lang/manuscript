// conform: tags=closures,diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=documentation/core-language/basics/grammar.md:88
fn example() Int {
	return apply(transform: fn(value Int) Int => return value - 1, value: 3)
}
// expect-error: MS2001 5:12 unknown binding apply; run 'ms search apply' to look up stdlib or project symbols
