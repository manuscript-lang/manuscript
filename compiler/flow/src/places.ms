// Places: a local, or a field path below a local. Every operation in the flow graph
// names a place by id, so no pass matches names or text. Place ids 0..locals are the
// locals themselves; field places are interned after them.

export NO_PLACE UInt32 := 4294967295

export type Places {
	locals Int
	// For each place, the place it is a field of (NO_PLACE for a local) and the field.
	parent List[UInt32]
	field List[UInt32]
	children List[List[UInt32]]
	index Map[Int, UInt32]
}

export fn places_new(locals Int) Places {
	var parent = List[UInt32]()
	var field = List[UInt32]()
	var children = List[List[UInt32]]()

	for _i in 0..locals {
		parent.append(NO_PLACE)
		field.append(0)
		children.append(List[UInt32]())
	}

	return Places(locals, parent, field, children, Map[Int, UInt32]())
}

fn field_key(parent, field UInt32) Int => (parent.to_int() * 65536 + field.to_int())

// The place for `field` of `parent`, created on first use.
fn var Places.field_of(parent, field UInt32) UInt32 {
	key := field_key(parent, field)
	found := self.index.get(key)
	if found != null { return found }

	id := self.parent.length().to_uint32() or 0
	self.parent.append(parent)
	self.field.append(field)
	self.children.append(List[UInt32]())
	self.children[parent.to_int()].append(id)
	self.index[key] = id
	return id
}

fn Places.count() Int => self.parent.length()

// The local a place lives in.
fn Places.root(place UInt32) UInt32 {
	var at = place
	while self.parent[at.to_int()] != NO_PLACE {
		at = self.parent[at.to_int()]
	}
	return at
}

// Whether `inner` is `outer` or a field path below it.
fn Places.within(outer, inner UInt32) Bool {
	var at = inner

	while true {
		if at == outer { return true }
		if self.parent[at.to_int()] == NO_PLACE { return false }

		at = self.parent[at.to_int()]
	}

	return false
}
