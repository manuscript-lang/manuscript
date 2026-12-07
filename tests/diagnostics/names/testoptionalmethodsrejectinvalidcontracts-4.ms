// conform: tags=alternatives,diagnostics,faults,formatter,generics,optional,records,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/optional_test.go:71 TestNullableMethodsRejectInvalidContracts
import panic from "@std/core.ms"

enum Nullable[T] {
	T
	null
}

fn wrong(value Int?) Int {
	return value or panic("called get() on null")
}
// expect-error: MS2001 6:1 declaration Nullable reuses a prelude name; rename it, because Nullable always refers to the standard declaration
