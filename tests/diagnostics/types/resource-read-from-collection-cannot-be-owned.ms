// conform: tags=scope-cleanup,tier-core
// conform: phase=check
// A value read out of a list or map with `get` stays in the collection. Returning it or
// storing it in another owner would make a second owner: a resource would close twice
// and a plain value needs `.clone()`. Read it in place instead.
import panic from "@std/core.ms"

type Handle {
	id Int
}

fn move Handle.close() Void! {
	print("closed")
}

type Holder {
	handle Handle
}

fn returned(hold handles List[Handle], i UInt) &Handle? {
	return handles[i]
}

fn from_map(hold handles Map[Int, Handle], key Int) &Handle? {
	return handles.get(key)
}

export fn main() Int {
	handles := [Handle(1), Handle(2)]
	var moved = List[Handle]()
	moved.append(handles[0])

	holder := Holder(handles[1])
	var last = List[Handle]()
	last.append(handles.last() or panic("called get() on null"))
	return (
		holder.handle.id + (moved.length().to_int() or 0)
		+ (returned(handles, 0) or panic("called get() on null")).id
		+ (from_map(Map[Int, Handle](), 0) or panic("called get() on null")).id
	)
}

fn first(move handles List[Handle]) Handle {
	return handles[0]
}

fn first_or(move handles List[Handle]) Handle {
	return handles.get_or(0, Handle(0))
}

// A plain value read with `get` is rejected the same way; `.clone()` gives the new
// owner a copy.
fn copied(names List[String]) List[String] {
	var out = List[String]()
	out.append(names[0])
	return out
}
// expect-error: MS3000 25:20 `handles.get(..)` reads an element that `handles` keeps, and this position would close it a second time; use it in place
// expect-error: MS3000 48:20 `handles.get_or(..)` reads an element that `handles` keeps, and this position would close it a second time; use it in place
// expect-error: MS3000 31:18 `handles[0]` belongs to `handles`, so a new owner would close it a second time; use it in place, or take it out with `pop`
// expect-error: MS3000 33:22 `handles[1]` belongs to `handles`, so a new owner would close it a second time; use it in place, or take it out with `pop`
// expect-error: MS3000 44:12 `handles[0]` belongs to `handles`, so a new owner would close it a second time; use it in place, or take it out with `pop`
// expect-error: MS3000 55:16 `names[0]` belongs to `names`, so a new owner would get a hidden copy; use it in place, or write `names[0].clone()` only if a second owner is truly needed
