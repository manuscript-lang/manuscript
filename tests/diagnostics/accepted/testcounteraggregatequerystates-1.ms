// conform: tags=control-flow,diagnostics,formatter,generics,interfaces,lists,modules,records,stdlib-cleanup,tier-stdlib
// conform: phase=check,parse
// conform: origin=tests/e2e/counter_aggregate_test.go:16 TestCounterAggregateQueryStates
import Closeable from "@std/core.ms"

type AggregateResource {
	visits List[Int]
}

fn move AggregateResource.close() Void! {
	self.visits.append(1)
}

interface AggregateCounter {
	var fn bump(by Int) Int
	var fn lower(by Int) Int
}

type AggregateCell {
	total Int
}

fn var AggregateCell.bump(by Int) Int {
	self.total += by
	return self.total
}

fn var AggregateCell.lower(by Int) Int {
	self.total -= by
	return self.total
}

fn identity[T](hold value &T) &T => return value
// expect-exit: 0
