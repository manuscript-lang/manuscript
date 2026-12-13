// conform: tags=diagnostics,formatter,records,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/field_defaults_test.go:13 TestFieldDefaultBoundaries
type Options {
	count Int = count
}
// expect-error: MS2001 5:17 unknown binding count; run 'ms search count' to look up stdlib or project symbols
