type DequeSlot[T] {
	value T
}

/*
A growable double-ended queue: O(1) amortized push and pop at both ends and O(1) indexed reads.
Use `.clone()` for an independent deque when its elements are Clonable; assigning a deque moves it.
Use `Queue` for plain first-in, first-out work, and `Deque` when either end is pushed or popped, such as a sliding window or work stealing.
*/
export type Deque[T] {
	// Ring-buffer storage; `null` marks unused slots. Internal state: use the
	// operations, not this field.
	slots List[DequeSlot[T]?] = []
	// Index in `slots` of the front value. Internal state.
	start UInt = 0
	// Number of values held. Internal state; read it with `length()`.
	size UInt = 0
}

// Reports whether the deque holds no values.
fn Deque[T].is_empty() Bool {
	return self.size == 0
}

// Reports whether two deques hold equal values in the same front-to-back order.
fn Deque[T Equal].equals(other &Deque[T]) Bool {
	if self.size != other.size { return false }

	for i in 0..self.size {
		a := self.slots[slot_of(self, i)]
		b := other.slots[slot_of(other, i)]
		if a == null or b == null or a.value != b.value {
			return false
		}
	}

	return true
}

// Adds a value after the last one.
fn var Deque[T].push_back(value T) Void {
	if self.size == self.slots.length() {
		grow(self)
	}
	self.slots.set(slot_of(self, self.size), DequeSlot[T](value: value))
	self.size += 1
}

// Adds a value before the first one.
fn var Deque[T].push_front(value T) Void {
	if self.size == self.slots.length() {
		grow(self)
	}
	if self.start == 0 {
		self.start = self.slots.length()
	}
	self.start -= 1
	self.slots.set(self.start, DequeSlot[T](value: value))
	self.size += 1
}

// Removes and returns the first value, or `null` when empty.
fn var Deque[T].pop_front() T? {
	slot := pop_front_slot(self)
	if slot == null { return null }

	return slot.value
}

// Removes and returns the last value, or `null` when empty.
fn var Deque[T].pop_back() T? {
	slot := pop_back_slot(self)
	if slot == null { return null }

	return slot.value
}

// Returns the first value without removing it, or `null` when empty.
fn hold Deque[T].front() &T? {
	if self.size == 0 { return null }

	slot := self.slots[self.start]
	if slot == null { return null }

	return slot.value
}

// Returns the last value without removing it, or `null` when empty.
fn hold Deque[T].back() &T? {
	if self.size == 0 { return null }

	slot := self.slots[slot_of(self, self.size - 1)]
	if slot == null { return null }

	return slot.value
}

// Removes every value and releases the storage.
fn var Deque[T].clear() Void {
	self.slots = []
	self.start = 0
	self.size = 0
}

/*
Turns the deque like a ring buffer. Moves `by` values from the front to the back, one at a time, so the value `by` places in becomes the front;
a negative `by` moves values from the back to the front. Any magnitude is reduced modulo the length, and an empty deque is unchanged.
Example: with 1, 2, 3, 4 queued, `rotate(1)` leaves 2, 3, 4, 1.
*/
fn var Deque[T].rotate(by Int) Void {
	if self.size < 2 { return }

	count := self.size.to_int() or 0
	var steps = by % count

	// Choose the shorter direction after reducing the signed `by`.
	// Half-turn ties keep their original direction; Int.min is never negated.
	if steps > count / 2 {
		steps -= count
	} else if steps < -(count / 2) {
		steps += count
	}

	while steps > 0 {
		slot := pop_front_slot(self)
		if slot != null {
			self.push_back(slot.value)
		}
		steps -= 1
	}

	while steps < 0 {
		slot := pop_back_slot(self)
		if slot != null {
			self.push_front(slot.value)
		}
		steps += 1
	}
}

// Returns a new list of copies of the values from front to back.
fn Deque[T Clonable].to_list() List[T] {
	var out = List[T](reserve: self.size)

	for index in 0..self.size {
		slot := self.slots[slot_of(self, index)]
		if slot != null {
			out.append(slot.value.clone())
		}
	}

	return out
}

// Returns the number of values in the deque.
fn Deque[T].length() UInt {
	return self.size
}

// Returns the value at `index` counted from the front, or `null` when out of range.
fn hold Deque[T].get(index UInt) &T? {
	if index >= self.size { return null }

	slot := self.slots[slot_of(self, index)]
	if slot == null { return null }

	return slot.value
}

// Doubles the ring buffer. A full buffer holds the values from `start` to the end,
// then those before `start`; moving the first run to the end of the larger buffer
// keeps that order and moves each value once.
fn grow[T](var deque &Deque[T]) Void {
	capacity := deque.slots.length()
	var next = capacity * 2
	if next == 0 {
		next = 4
	}

	shift := next - capacity
	for slot in capacity..next {
		deque.slots.append(null)
	}

	// Growth moves the shorter side of the wrapped ring into the newly appended null
	// slots via swap (moving at most half the buffer, and nothing when `start == 0`).
	if deque.start == 0 { return }

	if deque.start <= capacity - deque.start {
		for at in 0..deque.start {
			deque.slots.swap(at, capacity + at)
		}
	} else {
		for k in 0..capacity - deque.start {
			at := capacity - 1 - k
			deque.slots.swap(at, at + shift)
		}

		deque.start += shift
	}
}

// Returns the ring-buffer index of the value `offset` places after the front. `offset`
// is at most the capacity.
fn slot_of[T](deque &Deque[T], offset UInt) UInt {
	at := deque.start + offset
	capacity := deque.slots.length()
	if at >= capacity { return at - capacity }

	return at
}

fn pop_front_slot[T](var deque &Deque[T]) DequeSlot[T]? {
	if deque.size == 0 { return null }

	slot := deque.slots.replace(deque.start, null)
	deque.start += 1
	if deque.start == deque.slots.length() {
		deque.start = 0
	}
	deque.size -= 1
	return slot
}

fn pop_back_slot[T](var deque &Deque[T]) DequeSlot[T]? {
	if deque.size == 0 { return null }

	index := slot_of(deque, deque.size - 1)
	slot := deque.slots.replace(index, null)
	deque.size -= 1
	return slot
}
