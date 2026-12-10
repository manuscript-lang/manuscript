// conform: tags=control-flow,diagnostics,formatter,interfaces,maps,records,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/local_int_map_test.go:61 TestClosedLocalIntMapRejectsCustomKeyEvidence
type Key {
	value Int
}

fn Key.equals(other &Key) Bool => true

fn Key.hash() Int => 0

fn probe() UInt {
	var values = Map[Key, Int]()
	values.add(Key(1), 10)
	values.add(Key(2), 20)
	return values.length()
}
// expect-exit: 0
