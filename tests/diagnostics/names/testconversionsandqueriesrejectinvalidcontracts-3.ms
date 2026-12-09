// conform: tags=alternatives,diagnostics,formatter,generics,optional,records,strings,tier-core,try-result
// conform: phase=check,parse
// conform: origin=pkg/compiler/conversions_queries_test.go:21 TestConversionsAndQueriesRejectInvalidContracts
enum Nullable[T] {
	T
	null
}

fn wrong(value Int?) Int! => ok_or(value, Error("missing"))
// expect-error: MS2001 4:1 declaration Nullable reuses a prelude name; rename it, because Nullable always refers to the standard declaration
