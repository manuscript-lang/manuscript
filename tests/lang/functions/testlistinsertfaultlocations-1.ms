// conform: tags=formatter,functions,tier-core
// conform: phase=run,parse
// conform: origin=tests/e2e/list_parity_test.go:12 TestListInsertFaultLocations
export fn main() Void {
	var values = [1, 2]
	values.insert(3, 9)
	void values.length()
}
// expect-exit: 134
// expect-stderr: List.insert: index must be between 0 and 2, found 3
// expect-stderr:   at @std/collections/collections.ms:<LINE> in list_index_fault
// expect-stderr:   at @std/collections/collections.ms:<LINE> in List.insert
// expect-stderr:   at testlistinsertfaultlocations-1.ms:6 in main
