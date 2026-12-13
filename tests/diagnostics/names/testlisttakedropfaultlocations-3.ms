// conform: tags=diagnostics,formatter,lists,tier-core
// conform: phase=check,parse
// conform: origin=tests/e2e/list_take_drop_test.go:23 TestListTakeDropFaultLocations
export fn main() Int {
	empty List[Int] := []
	part := empty.METHOD(-7)
	return part.length()
}
// expect-error: MS2001 6:19 unknown or ambiguous member METHOD on List[Int]; run 'ms search List' to see its members
