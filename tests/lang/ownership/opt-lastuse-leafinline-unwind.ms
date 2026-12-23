// conform: tags=ownership
// conform: phase=test
import (
	promise from "@std/concurrency/promise.ms",
	panic from "@std/core.ms",
	expect_error from "@std/test/test.ms",
)

type LeafItem {
	tag String
	boom Bool
}

fn LeafItem.clone() LeafItem {
	if self.boom {
		panic("boom-clone")
	}
	return LeafItem(tag: self.tag.clone(), boom: self.boom)
}

fn make_leaf_item(pfx &String, boom Bool) LeafItem {
	return LeafItem(tag: pfx.repeat(8), boom: boom)
}

test "leaf-inlined constructor before unwinding call does not double-drop on unwind" {
	r := promise(
		() => {
			var m Map[LeafItem, String] = {}
			k := make_leaf_item("uk-", true)
			m.update(k, "init-".repeat(8), (v) => v.concat("!"))
			return ok(m.length().to_int() or 0)
		}
	).wait()
	_ := expect_error(r)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
