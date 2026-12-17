import Deque from "@std/collections/deque.ms"

// A mutable first-in, first-out queue. Assigning it moves it; `.clone()` makes an
// independent queue when its elements are Clonable. An omitted or `null` capacity
// means the queue grows as needed and has no limit.
export type Queue[T] {
	// Maximum number of items. Omitted or `null` means unbounded; a capacity of zero
	// is always full.
	capacity UInt?
	// The pending values, oldest first. Internal state: use the operations, not this
	// field.
	items Deque[T] = Deque[T]()
}

// Adds a value and returns true, or returns false when a bounded queue is full. A
// capacity of zero is always full.
fn var Queue[T].enqueue(value T) Bool {
	limit := self.capacity
	if limit != null and self.length() >= limit { return false }

	self.items.push_back(value)
	return true
}

// Removes and returns the oldest value, or `null` when empty.
fn var Queue[T].dequeue() T? {
	return self.items.pop_front()
}

// Returns the oldest value without removing it, or `null` when the queue is empty.
fn hold Queue[T].peek() &T? {
	return self.items.front()
}

// Reports whether `dequeue` and `peek` would return `null`.
fn Queue[T].is_empty() Bool {
	return self.items.is_empty()
}

// Returns the number of values currently waiting in the queue.
fn Queue[T].length() UInt {
	return self.items.length()
}

// Reports whether two queues hold equal values in the same order with the same
// capacity.
fn Queue[T Equal].equals(other &Queue[T]) Bool {
	return self.capacity == other.capacity and self.items == other.items
}

// Returns the value `index` places after the oldest, or `null` when out of range.
fn hold Queue[T].get(index UInt) &T? {
	return self.items.get(index)
}

// A waiting value and its enqueue sequence number.
export type HeapEntry[T] {
	// The waiting value. Internal state of `PriorityQueue`.
	value T
	// Enqueue sequence number; the smaller dequeues first among equal priorities.
	// Internal state.
	order Int
}

// A queue whose values dequeue in their `Comparable` order, smallest first; equal
// priorities stay first in, first out. To order by something else, wrap the value in a
// record that implements `Comparable`. Assigning a priority queue moves it; `.clone()`
// makes an independent queue when its elements are Clonable.
export type PriorityQueue[T Comparable] {
	// Maximum number of items. Omitted or `null` means unbounded; a capacity of zero
	// is always full.
	capacity UInt?
	// Binary heap of waiting values, each with its enqueue sequence number (the smaller
	// breaks ties between equal priorities). One list, so the two never fall out of
	// step. Internal state: use the operations, not this field.
	heap List[HeapEntry[T]] = []
	// Next enqueue sequence number. Internal state.
	next_order Int = 0
}

// Adds a value and returns true, or returns false when a bounded queue is full. A
// capacity of zero is always full.
fn var PriorityQueue[T].enqueue(value T) Bool {
	limit := self.capacity
	if limit != null and self.heap.length() >= limit { return false }

	self.heap.append(HeapEntry(value: value, order: self.next_order))
	self.next_order += 1
	sift_up(self.heap, self.heap.length() - 1)
	return true
}

// Removes and returns the next value by priority, or `null` when empty.
fn var PriorityQueue[T].dequeue() T? {
	count := self.heap.length()
	if count == 0 { return null }

	if count > 1 { self.heap.swap(0, count - 1) }

	top := self.heap.pop()
	if top == null { return null }

	if count > 2 { sift_down(self.heap) }
	return top.value
}

// Returns the next value by priority without removing it, or `null` when empty.
fn hold PriorityQueue[T].peek() &T? {
	if self.heap.is_empty() { return null }
	return self.heap[0].value
}

// Reports whether the queue has no values to peek or dequeue.
fn PriorityQueue[T].is_empty() Bool {
	return self.heap.is_empty()
}

// Returns the number of enqueued values, independent of their priorities.
fn PriorityQueue[T].length() UInt {
	return self.heap.length()
}

// Reports whether the entry at `a` dequeues before the entry at `b`.
fn before[T Comparable](heap &List[HeapEntry[T]], a, b UInt) Bool {
	first := heap[a]
	second := heap[b]
	order := first.value.compare(second.value)
	if order != 0 { return order < 0 }

	return first.order < second.order
}

// Moves the entry at `start` up while it dequeues before its parent.
fn sift_up[T Comparable](var heap &List[HeapEntry[T]], start UInt) Void {
	if start >= heap.length() { return }

	var at = start

	while at > 0 {
		parent := (at - 1) >> 1
		if not before(heap, at, parent) { break }

		heap.swap(at, parent)
		at = parent
	}
}

/*
Moves the root entry down the path of earlier children to the bottom, then back up to where it belongs:
one comparison per level on the way down instead of two, since a displaced last entry usually belongs near the bottom.
The loop runs while the entry has a left child, and the direct branch checks let the compiler prove every index in range.
*/
fn sift_down[T Comparable](var heap &List[HeapEntry[T]]) Void {
	size := heap.length()
	if size < 2 { return }

	parents := size >> 1
	var at UInt = 0

	while at < parents {
		left := (at << 1) | 1
		right := left + 1

		if right < size and before(heap, right, left) {
			heap.swap(right, at)
			at = right
		} else {
			heap.swap(left, at)
			at = left
		}
	}

	sift_up(heap, at)
}
