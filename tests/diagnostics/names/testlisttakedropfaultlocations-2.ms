// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=tests/e2e/list_take_drop_test.go:18 TestListTakeDropFaultLocations
export fn main() Int {
	copy := [1, 2].METHOD
	part := copy(count: -7)
	return part.length()
}
// expect-error: MS2001 5:20 unknown or ambiguous member METHOD on List[Int]; run 'ms search List' to see its members
