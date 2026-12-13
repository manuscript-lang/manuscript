// conform: tags=diagnostics,formatter,optional,strings,tier-core,try-result
// conform: phase=check,parse
// conform: origin=pkg/compiler/optional_test.go:68 TestNullableMethodsRejectInvalidContracts
fn wrong(value &Int!) Bool {
	return value.is_some()
}
// expect-error: MS2001 5:18 unknown or ambiguous member is_some on Int!; run 'ms search Result' to see its members
