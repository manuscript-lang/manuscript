// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=tests/e2e/list_take_drop_test.go:13 TestListTakeDropFaultLocations
export fn main() Int {
	values := [1, 2]
	part := values.METHOD(-7)
	return part.length()
}
// expect-error: MS2001 6:20 unknown or ambiguous member METHOD on List[Int]; run 'ms search List' to see its members
