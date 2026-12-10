// conform: tags=control-flow,formatter,interfaces,modules,mutation,numbers,parser,records,stdlib-cleanup,stdlib-collections,strings,tier-stdlib,scope-cleanup
// conform: phase=parse
// conform: origin=bench/perf/lowering/production.ms
import Closeable from "@std/core.ms"

type Resource {
	value Int
}

fn Resource.close() Void! => return ok()

fn empty(value Int) Int => value

fn kept(resource &Resource) Int {
	void resource
	return 1
}

fn ints(left, right, limit Int, resource &Resource) Int {
	void resource

	var count = 0
	for index in 0..limit {
		if left == right { count += 1 }
	}
	return count
}

fn floats(left, right Float, limit Int, resource &Resource) Int {
	void resource

	var count = 0
	for index in 0..limit {
		if left == right { count += 1 }
	}
	return count
}

fn bools(left, right Bool, limit Int, resource &Resource) Int {
	void resource

	var count = 0
	for index in 0..limit {
		if left == right { count += 1 }
	}
	return count
}

fn strings(left, right &String, limit Int, resource &Resource) Int {
	void resource

	var count = 0
	for index in 0..limit {
		if left == right { count += 1 }
	}
	return count
}
// expect-format: unchanged
