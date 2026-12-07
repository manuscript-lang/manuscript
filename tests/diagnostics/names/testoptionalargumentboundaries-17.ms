// conform: tags=alternatives,diagnostics,formatter,generics,optional,records,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/optional_test.go:53 TestNullableArgumentBoundaries
enum Nullable[T] {
	T
	null
}

fn f(value Int?) Void => return

fn call() Void => f(4)
// expect-error: MS2001 4:1 declaration Nullable reuses a prelude name; rename it, because Nullable always refers to the standard declaration
