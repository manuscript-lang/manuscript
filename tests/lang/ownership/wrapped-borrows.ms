// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	panic from "@std/core.ms",
	expect_equal from "@std/test/test.ms",
)

type Row {
	name String
	tags List[String]
}

type Bad {
	why String
}

fn first_tag(hold r Row) &String? {
	return r.tags[0]
}

fn named(r Row) String!Bad {
	return ok(r.name.clone())
}

fn relay(hold result Row!Bad, var visits List[Int]) &Row!Bad {
	visits.append(1)
	return result
}

fn tail(result Row!Bad, var visits List[Int]) String!Bad {
	row := relay(result, visits).clone()?
	return ok(row.name.clone())
}

fn make(n Int) Row {
	return Row(
		f"row-{n}-with-a-heap-allocated-name",
		[f"tag-{n}-with-a-heap-allocated-text"],
	)
}

test "wrapped parts are references into their arguments" {
	var visits List[Int] = []
	r := make(1)
	o String? := r.name
	k Row!Bad := ok(r.clone())
	(
		expect_equal(
			first_tag(r) or panic("called get() on null"),
			"tag-1-with-a-heap-allocated-text",
		)?
	)
	expect_equal(named(r).get(), "row-1-with-a-heap-allocated-name")?
	expect_equal(o or panic("called get() on null"), r.name)?
	expect_equal(k.get().tags.length(), 1)?

	good Row!Bad := ok(make(2))
	expect_equal(tail(good, visits).get(), "row-2-with-a-heap-allocated-name")?

	bad Row!Bad := error(Bad("a failure with a heap allocated reason"))
	(
		expect_equal(
			tail(bad, visits).err().why,
			"a failure with a heap allocated reason",
		)?
	)
	(expect_equal(tail(ok(make(3)), visits).get(), "row-3-with-a-heap-allocated-name")?)
	expect_equal(visits, [1, 1, 1])?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
