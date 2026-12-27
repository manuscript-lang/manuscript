// ms: allow_effect ffi

// Bounds-checked insertion-ordered hash table backing `Map[K, V]` and `Set[T]`.
// `Table[E]` is opaque outside this module and matches the 48-byte `MsMap` ABI layout
// `{ slots, index, len, used, cap, mask }`. Every slot and index access goes through
// bounds-checked `buf_slot_at` / `buf_view_at`, so no code can read or write outside
// the table's allocations.
import (
	Ptr from "@std/c.ms",

	memmove, memset, ms_alloc_zeroed, ms_free from "@std/internal/abi/c.ms",
	msrt_bits_wrapping_add, msrt_bits_wrapping_subtract, msrt_post_fault,
	msrt_realloc from "@std/internal/abi/runtime.ms",
	buf_slot_at, buf_slot_hash, buf_view_at from "@std/internal/runtime/buf.ms",
	mem_size, ptr_init, ptr_take from "@std/internal/runtime/mem.ms",
)

// Top bit set on live entries' leading `UInt64` hash word.
TABLE_LIVE_BIT UInt64 := 0x8000000000000000
// Low-half tombstone sentinel in the open-addressing index.
TABLE_INDEX_REMOVED UInt64 := 0xffffffff
// High-half tag mask in an index word.
TABLE_TAG_MASK UInt64 := 0xffffffff00000000
// Low-half slot-number mask in an index word.
TABLE_SLOT_MASK UInt64 := 0xffffffff
MIN_CAP UInt := 8
COMPACT_MIN_USED UInt := 32
MAX_CAP UInt := 0x7fffffff

// Entry layout for `Map[K, V]`: leading live-tagged hash word, key, value.
export type MapSlot[K, V] {
	hash UInt64
	key K
	value V
}

// Entry layout for `Set[T]`: leading live-tagged hash word, key.
export type SetSlot[T] {
	hash UInt64
	key T
}

// Opaque 48-byte insertion-ordered hash table matching `MsMap`.
export opaque type Table[E] {
	slots Ptr[E]?
	index Ptr[UInt64]?
	len UInt = 0
	used UInt = 0
	cap UInt = 0
	mask UInt = 0
}

// Returns an empty table.
export fn table_empty[E]() Table[E] {
	return Table[E]()
}

// Converts a signed `Hashable.hash()` result into a live-tagged 64-bit hash word.
export fn table_live_hash(raw Int) UInt64 {
	return raw.to_uint64_wrapping() | TABLE_LIVE_BIT
}

// Computes the starting index bucket for `hash` and `mask`.
fn table_home(hash UInt64, mask UInt) UInt {
	return (hash ^ (hash >> 32)) & mask
}

fn uadd_wrap(a, b UInt) UInt {
	return msrt_bits_wrapping_add(a.to_int_wrapping(), b.to_int_wrapping()).to_uint64_wrapping()
}

fn usub_wrap(a, b UInt) UInt {
	return msrt_bits_wrapping_subtract(a.to_int_wrapping(), b.to_int_wrapping()).to_uint64_wrapping()
}

// Result of probing a hash table for a key (16 bytes, returned in registers).
export type ProbeResult {
	pos UInt = 0
	found, has_insert Bool = false
}

// Returns the bucket position for insertion, or `null` when the table is empty or the
// key was found.
fn ProbeResult.insert_at() UInt? {
	if self.has_insert { return self.pos }
	return null
}

// Finds the live slot matching `key` and live-tagged `hash`, or `null` when absent.
export fn table_find[E, K](
	t &Table[E],
	key &K,
	hash UInt64,
	eq fn(&E, UInt64, &K) Bool
) UInt? {
	idx_ptr := t.index
	if idx_ptr == null { return null }

	mask := t.mask
	nbuckets := uadd_wrap(mask, 1)
	tag := hash & TABLE_TAG_MASK
	var pos = table_home(hash, mask)

	while true {
		word := buf_view_at[UInt64](idx_ptr, nbuckets, pos)
		if word == 0 { return null }

		if (word & TABLE_TAG_MASK) == tag {
			slot_num := usub_wrap(word & TABLE_SLOT_MASK, 1)
			if eq(t.slot_view(slot_num), hash, key) {
				return slot_num
			}
		}

		pos = uadd_wrap(pos, 1) & mask
	}
}

// Probes `t` for `key` with live-tagged `hash`, comparing matching-hash slots via `eq`.
export fn table_probe[E, K](
	t &Table[E],
	key &K,
	hash UInt64,
	eq fn(&E, UInt64, &K) Bool
) ProbeResult {
	idx_ptr := t.index
	if idx_ptr == null { return ProbeResult() }

	mask := t.mask
	nbuckets := uadd_wrap(mask, 1)
	tag := hash & TABLE_TAG_MASK
	var pos = table_home(hash, mask)
	var first_removed UInt? = null

	while true {
		word := buf_view_at[UInt64](idx_ptr, nbuckets, pos)
		if word == 0 {
			return ProbeResult(pos: first_removed or pos, has_insert: true)
		}

		if word == TABLE_INDEX_REMOVED {
			if first_removed == null { first_removed = pos }
		} else if (word & TABLE_TAG_MASK) == tag {
			slot_num := usub_wrap(word & TABLE_SLOT_MASK, 1)
			if eq(t.slot_view(slot_num), hash, key) {
				return ProbeResult(pos: slot_num, found: true)
			}
		}

		pos = uadd_wrap(pos, 1) & mask
	}
}

// Packs the hash tag and 1-based slot index into an index word.
fn table_index_word(hash UInt64, slot_num UInt) UInt64 {
	return (hash & TABLE_TAG_MASK) | (slot_num + 1)
}

// Releases every live entry (last first) and frees both backing buffers when owned.
fn move Table[E].drop() Void {
	if self.cap == 0 { return }

	var i = self.used

	while i > 0 {
		i -= 1

		slot := buf_slot_at[E](self.slots, self.used, i)
		if (buf_slot_hash[E](slot) & TABLE_LIVE_BIT) != 0 {
			gone := ptr_take[E](slot)
		}
	}

	ms_free(self.slots)

	idx := self.index
	if idx != null { ms_free(idx) }
}

// Returns the number of live entries.
fn Table[E].length() UInt {
	return self.len
}

// Returns the number of allocated entry slots (including holes) for ordered scans.
fn Table[E].slot_count() UInt {
	return self.used
}

// Returns the index bitmask (0 when empty).
fn Table[E].index_mask() UInt {
	return self.mask
}

// Reports whether the table has an index allocated.
fn Table[E].has_index() Bool {
	return self.index != null
}

// Reads the index word at `pos` (bounds-checked against `mask + 1`).
fn Table[E].bucket_at(pos UInt) UInt64 {
	return buf_view_at[UInt64](self.index, self.mask + 1, pos)
}

// Reports whether entry slot `at` is currently live.
fn Table[E].is_live(at UInt) Bool {
	if at >= self.used { return false }
	return (
		(
			buf_slot_hash[E](buf_slot_at[E](self.slots, self.used, at)) & TABLE_LIVE_BIT
		) != 0
	)
}

// Returns a borrowed view of entry slot `at` (bounds-checked against `used`).
fn hold Table[E].slot_view(at UInt) &E {
	return buf_view_at[E](self.slots, self.used, at)
}

// A cursor over live entries of a `Table[E]`, used by `for slot in table`.
opaque type TableIter[E] {
	used UInt
	at UInt = 0
	slots Ptr[E]?
}

// Advances the cursor to the next live entry and returns a borrowed view of it, or
// `null`.
fn var TableIter[E].next() &E? {
	while (
		self.at < self.used
		and (
			buf_slot_hash[E](buf_slot_at[E](self.slots, self.used, self.at))
			& TABLE_LIVE_BIT
		) == 0
	) {
		self.at += 1
	}
	if self.at >= self.used { return null }

	self.at += 1
	return buf_view_at[E](self.slots, self.used, self.at - 1)
}

// Returns a zero-allocation borrowed iterator over live entries in insertion order.
fn hold Table[E].iterate() TableIter[E] {
	return TableIter[E](slots: self.slots, used: self.used)
}

// Returns a pointer to entry slot `at` (bounds-checked against `used`).
fn Table[E].slot_ptr(at UInt) Ptr[E] {
	return buf_slot_at[E](self.slots, self.used, at)
}

// Returns a mutable borrow of entry slot `at` (bounds-checked against `used`).
fn var hold Table[E].slot_mut(at UInt) &E {
	return buf_view_at[E](self.slots, self.used, at)
}

// Appends `entry` into the next free slot and links it into the index at `bucket`
// (or probes from home if `bucket` is `null` or growth rebuilt the index).
fn var Table[E].insert_entry(hash UInt64, entry E, bucket UInt?) Void {
	var link_at = bucket

	if self.used == self.cap {
		grow(self)
		link_at = null
	}

	num := self.used
	slot := buf_slot_at[E](self.slots, self.cap, num)
	ptr_init[E](slot, entry)

	word := table_index_word(hash, num)
	la := link_at

	if la != null {
		put_bucket(self, la, word)
	} else {
		var pos = table_home(hash, self.mask)

		while true {
			cur := buf_view_at[UInt64](self.index, self.mask + 1, pos)

			if cur == 0 or cur == TABLE_INDEX_REMOVED {
				put_bucket(self, pos, word)
				break
			}

			pos = (pos + 1) & self.mask
		}
	}

	self.used += 1
	self.len += 1
}

// Drops entry `slot_num`, unlinks it from the index, and compacts if mostly holes.
fn var Table[E].take_slot(hash UInt64, slot_num UInt) E {
	slot := buf_slot_at[E](self.slots, self.used, slot_num)
	gone := ptr_take[E](slot)
	target := table_index_word(hash, slot_num)
	var pos = table_home(hash, self.mask)
	while buf_view_at[UInt64](self.index, self.mask + 1, pos) != target {
		pos = (pos + 1) & self.mask
	}
	put_bucket(self, pos, TABLE_INDEX_REMOVED)
	void memset(slot, 0, 8)
	self.len -= 1
	if self.used > COMPACT_MIN_USED and self.len < self.used / 2 {
		compact(self)
	}
	return gone
}

fn var Table[E].remove_slot(hash UInt64, slot_num UInt) Void {
	void self.take_slot(hash, slot_num)
}

// Removes all entries and frees backing storage.
fn var Table[E].clear() Void {
	if self.cap == 0 {
		self.slots = null
		self.index = null
		self.len = 0
		self.used = 0
		self.mask = 0
		return
	}

	while self.used > 0 {
		at := self.used - 1
		slot := buf_slot_at[E](self.slots, self.cap, at)

		if (buf_slot_hash[E](slot) & TABLE_LIVE_BIT) != 0 {
			gone := ptr_take[E](slot)
			self.used = at
			self.len -= 1
		} else {
			self.used = at
		}
	}

	ms_free(self.slots)

	idx := self.index
	if idx != null { ms_free(idx) }
	self.slots = null
	self.index = null
	self.len = 0
	self.used = 0
	self.cap = 0
	self.mask = 0
}

// Ensures room for at least `extra` more entries without rehashing.
fn var Table[E].reserve(extra UInt) Void {
	if extra == 0 { return }

	need := self.len + extra
	if need <= self.cap or need > MAX_CAP { return }

	var next = next_pow2(need)
	if next < 2 { next = 2 }
	resize_slots(self, next)
	rebuild_index(self, next * 2)
}

fn put_bucket[E](var t &Table[E], pos UInt, word UInt64) Void {
	ptr_init[UInt64](buf_slot_at[UInt64](t.index, t.mask + 1, pos), word)
}

fn next_pow2(n UInt) UInt {
	if n <= 1 { return 1 }

	var p UInt = 1
	while p < n { p *= 2 }
	return p
}

fn resize_slots[E](var t &Table[E], capacity UInt) Void {
	sz := mem_size[E]()
	bytes UInt := if sz == 0 { 1 } else { capacity * sz }
	fresh Ptr[E]? := msrt_realloc(t.slots, bytes)
	t.slots = fresh
	t.cap = capacity
}

fn rebuild_index[E](var t &Table[E], index_size UInt) Void {
	bytes := index_size * 8

	if t.index != null and index_size == t.mask + 1 {
		void memset(buf_slot_at[UInt64](t.index, index_size, 0), 0, bytes)
	} else {
		old_idx := t.index
		if old_idx != null { ms_free(old_idx) }
		t.index = ms_alloc_zeroed(bytes)
		t.mask = index_size - 1
	}

	var i UInt = 0

	while i < t.used {
		slot := buf_slot_at[E](t.slots, t.used, i)
		h := buf_slot_hash[E](slot)

		if (h & TABLE_LIVE_BIT) != 0 {
			var pos = table_home(h, t.mask)
			while buf_view_at[UInt64](t.index, t.mask + 1, pos) != 0 {
				pos = (pos + 1) & t.mask
			}
			put_bucket(t, pos, table_index_word(h, i))
		}

		i += 1
	}
}

fn compact[E](var t &Table[E]) Void {
	sz := mem_size[E]()
	var kept UInt = 0
	var i UInt = 0

	while i < t.used {
		src := buf_slot_at[E](t.slots, t.used, i)

		if (buf_slot_hash[E](src) & TABLE_LIVE_BIT) != 0 {
			if kept != i and sz > 0 {
				dst := buf_slot_at[E](t.slots, t.cap, kept)
				void memmove(dst, src, sz)
			}

			kept += 1
		}

		i += 1
	}

	t.used = kept

	var next = next_pow2(t.len * 2)
	if next < MIN_CAP { next = MIN_CAP }
	if next <= t.cap / 4 { resize_slots(t, next) }
	rebuild_index(t, t.cap * 2)
}

fn grow[E](var t &Table[E]) Void {
	if t.used > 0 and t.len * 2 <= t.used and t.cap > 0 {
		compact(t)
		return
	}

	next := if t.cap == 0 { MIN_CAP } else { t.cap * 2 }

	if next > MAX_CAP {
		msrt_post_fault(6, "map size overflow")
		return
	}

	resize_slots(t, next)
	rebuild_index(t, next * 2)
}
