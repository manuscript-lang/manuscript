// conform: tags=diagnostics,formatter,optional,strings,tier-core,try-result
// conform: phase=check,parse
// conform: origin=pkg/compiler/conversions_queries_test.go:11 TestConversionsAndQueriesRejectInvalidContracts
fn cause(value Int) String => "cause"

fn wrong(value Int?) Int! => value.ok_or_else(cause)
// expect-error: MS2001 6:36 unknown or ambiguous member ok_or_else on Int?; a nullable has no methods of its own: test 'x != null', default with 'x or default', or unwrap with '?'
