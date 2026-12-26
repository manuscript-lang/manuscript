type ScopeSlot[V] {
	value V
	depth UInt
}

type UndoEntry[K, V] {
	key K
	previous ScopeSlot[V]?
}

/*
A lexical scope map with O(1) average lookup and O(1) push, backed by a flat undo log
so `pop()` restores only the bindings introduced in the closed scope.
Use it for symbol tables, type environments, and nested variable contexts instead of
scanning a stack of maps on every lookup. Example:
`var env = ScopeMap[String, Int](); env.push(); env.define("x", 1)`.
*/
export type ScopeMap[K Hashable & Clonable, V] {
	// Current visible binding per key. Internal state: use the operations.
	latest Map[K, ScopeSlot[V]] = Map[K, ScopeSlot[V]]()
	// Undo trail of shadowed or newly introduced keys. Internal state.
	trail List[UndoEntry[K, V]] = []
	// Trail lengths saved at each active `push()`. Internal state.
	marks List[UInt] = []
}

// Opens a nested lexical scope.
fn var ScopeMap[K Hashable & Clonable, V].push() Void {
	self.marks.append(self.trail.length())
}

// Closes the innermost scope and restores any shadowed bindings from outer scopes.
// Does nothing when no scope has been pushed.
fn var ScopeMap[K Hashable & Clonable, V].pop() Void {
	mark := self.marks.pop()
	if mark == null { return }

	while self.trail.length() > mark {
		entry := self.trail.pop()
		if entry == null { break }

		prev := entry.previous

		if prev != null {
			self.latest.add(entry.key, prev)
		} else {
			self.latest.remove(entry.key)
		}
	}
}

// Runs `body` inside a pushed scope and always pops the scope before returning.
fn var ScopeMap[K Hashable & Clonable, V].with_scope[R](
	body fn(var &ScopeMap[K, V]) R
) R {
	self.push()

	result := body(self)
	self.pop()
	return result
}

// Binds `key` to `value` in the current scope. Returns `true` when inserted and
// `false` (leaving the existing binding untouched) when `key` is already defined at
// the current depth.
fn var ScopeMap[K Hashable & Clonable, V].define(key K, value V) Bool {
	depth := self.marks.length()
	existing := self.latest.get(key)
	if existing != null and existing.depth == depth {
		return false
	}

	prev := self.latest.take(key)
	self.trail.append(UndoEntry[K, V](key: key.clone(), previous: prev))
	self.latest.add(key, ScopeSlot[V](value: value, depth: depth))
	return true
}

// Binds `key` to `value` in the current scope, replacing any existing binding at the
// same depth and recording undo state for outer scopes.
fn var ScopeMap[K Hashable & Clonable, V].set(key K, value V) Void {
	depth := self.marks.length()
	prev := self.latest.take(key)
	self.trail.append(UndoEntry[K, V](key: key.clone(), previous: prev))
	self.latest.add(key, ScopeSlot[V](value: value, depth: depth))
}

// Borrows the innermost visible value for `key`, or `null` when unbound.
fn hold ScopeMap[K Hashable & Clonable, V].lookup(key &K) &V? {
	slot := self.latest.get(key)
	if slot == null { return null }

	return slot.value
}

// Reports whether `key` is bound in any active scope.
fn ScopeMap[K Hashable & Clonable, V].contains(key &K) Bool {
	return self.latest.contains(key)
}

// Reports whether `key` is bound specifically in the innermost scope.
fn ScopeMap[K Hashable & Clonable, V].defined_in_current(key &K) Bool {
	slot := self.latest.get(key)
	return slot != null and slot.depth == self.marks.length()
}

// Returns the current nesting depth (0 before any `push()`).
fn ScopeMap[K Hashable & Clonable, V].depth() UInt {
	return self.marks.length()
}

// Returns the number of currently visible distinct keys.
fn ScopeMap[K Hashable & Clonable, V].length() UInt {
	return self.latest.length()
}

// Removes all bindings and closes all pushed scopes.
fn var ScopeMap[K Hashable & Clonable, V].clear() Void {
	self.latest.clear()
	self.trail.clear()
	self.marks.clear()
}
