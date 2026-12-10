// conform: tags=diagnostics,formatter,lists,match,mutation,optional,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/diagnostic_fixes_test.go:76 TestStatementMatchDiscardsArmValues
fn f(var xs &List[Int], o Int?) Void {
	var n = 0

	match o {
		v => {
			n = v
			xs.set(index: 0, value: 5)
		}
		null => {
			n = 2
		}
	}

	xs.append(n)
}
// expect-exit: 0
