// conform: tags=diagnostics,formatter,records,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/prelude_test.go:110 TestPreludeNamesCannotBeRedeclared
type Nullable {
	value Int
}
// expect-error: MS2001 4:1 declaration Nullable reuses a prelude name; rename it, because Nullable always refers to the standard declaration
