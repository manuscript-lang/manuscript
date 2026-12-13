// conform: tags=diagnostics,formatter,lists,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/list_take_drop_test.go:14 TestListTakeDropRejectInvalidContracts
fn wrong() List[Int] {
	copy := [1].METHOD
	return copy(length: 1)
}
// expect-error: MS2001 5:17 unknown or ambiguous member METHOD on List[Int]; run 'ms search List' to see its members
