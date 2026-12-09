// conform: tags=diagnostics,formatter,strings,tier-core,try-result
// conform: phase=check,parse
// conform: origin=pkg/build/library_test.go:79 TestCommonErrorRejectsInvalidContractPatterns
fn count() Int! {
	return ok(value: 1)
}

fn wrong() String! {
	return count()
}
// expect-error: MS3001 9:12 expected String!, found Int! (in the return value)
