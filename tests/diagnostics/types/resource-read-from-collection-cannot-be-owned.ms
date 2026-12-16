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

fn returned(hold handles &List[Handle], i UInt) &Handle? {
	return handles[i]
}

fn from_map(hold handles &Map[Int, Handle], key Int) &Handle? {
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

fn first(handles List[Handle]) Handle {
	return handles[0]
}

fn first_or(handles List[Handle]) Handle {
	return handles.get_or(0, Handle(0))
}

// A plain value read with `get` is rejected the same way; `.clone()` gives the new
// owner a copy.
fn copied(names &List[String]) List[String] {
	var out = List[String]()
	out.append(names[0])
	return out
}
// expect-error: MS3000 35:10 cannot move value borrowed from `handles` into a new owner; call `.clone()` to copy it
// expect-error: MS3000 44:5 cannot return a borrowed value; call `.clone()` to return an owned copy, or mark the source parameter `hold`
// expect-error: MS3000 48:5 returned borrow outlives temporary value; return an owned `.clone()` instead
// expect-error: MS3000 55:9 cannot move borrowed value `names` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
