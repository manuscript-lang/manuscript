+++
title = "Ownership rules"
weight = 6
+++

# Ownership rules

The ownership layer (`src/compiler/own`) enforces Manuscript's one-owner memory model and provides the move, borrow, mutation, and close facts used by lowering (`src/compiler/lower`). Conformance fixtures tagged `aliasing` come from before the value-semantics migration and are excluded from the gate.

## Memory model

- **Value classes.**
  - **Copy (scalars):** primitives (`Int`, `UInt*`, `Int*`, `Float`, `Float32`, `Bool`, `Void`) and payload-free `enum` values copy implicitly.
  - **Move (owned values):** `String`, `Bytes`, `type` values, payload `enum`s, `List`, `Map`, `Set`, and other collections have one owner, move at their last use, and duplicate only through explicit `.clone()`.
  - **Resource (`Closeable`):** types with `move fn close() Void!` (and `type`/`enum`/`T?`/`T!`/collection values holding one) are move-only, never `Clonable`, and close deterministically at scope exit or replacement.
- **Explicit parameter and result modes.** Signatures state how every parameter is treated; callers never rely on hidden body inference:
  - **Move (default):** `fn keep(item Item)` takes ownership of the argument; the caller's name is dead after the call. A scalar parameter copies.
  - **`var` (exclusive mutation):** `fn f(var xs &List[Int])` mutates `xs` in place (`fn var Type.m(...)` for methods; `var fn m(...)` in interfaces). Call sites write `f(xs)`, never `f(var xs)`.
  - **`&T` (borrow):** `fn show(item &Item)` reads the argument in place and the caller keeps it. A body that stores, returns, or hands on a `&T` parameter is an error. A plain type takes no `&`. `move` stays on a receiver that consumes the value (`fn move Item.close()`) and on callback parameters (below).
  - **`hold` and `&T` (borrowed views):** `hold` before a parameter (`fn hold` on a receiver) ties the `&T` return value to that argument (`&` with no space: `&String`, `&List[U]`), keeping the source frozen until the result's last use. Returning a part without `&` requires an owned value or `.clone()`.
  - **Function values:** a function-typed parameter borrows its callback (non-escaping) unless the callee stores or returns it, which says `move` on that parameter (`fn(move fn() Int) fn() Int`). `&fn` does not exist, so function-typed parameters take no `hold`.
- **`Clonable` and `Closeable`.**
  - Generic code that duplicates a value requires `T Clonable` (`value.clone()`). Native resource handles are never `Clonable`.
  - Overwriting or removing from a live container (`r.f = x`, `xs[i] = v`, `xs.set`, `xs.remove`, `m.add`, `m.remove`, `m.clear`) closes replaced resources first (`xs.pop()` returns ownership to the caller).

## Borrows, aliasing, and partial moves

- **Lexical borrows:** bindings such as `x := a.b`, `x := xs[i]`, `x := m.get(k)`, `match` payloads, and `for` loop variables borrow their origin until their last use. While borrowed, the origin cannot be mutated, reassigned, or moved.
- **Exclusive `var` borrows:** `var x = a.b` / `var x = xs[i]` (and `if var x = m.get(k)` / `if var x = m[k]?`) bind an exclusive mutable borrow of a mutable origin; until its last use the overlapping origin can be neither changed nor read through its owner. Primitives copy instead.
- **No overlapping `var` / moved arguments:** calls reject overlapping operands when one argument is `var` or moved (`f(var r, r.items)`). Computed `Copy` values (`f(var xs, xs.length())`) are allowed.
- **Partial moves:** an owned `type` binding or parameter can move an individual field out at that field's last use (`return b.items`); sibling fields remain usable while remaining resource fields close on scope exit. A resource field of a `var` record leaves only at the record's last use; to keep using the record, bind the field and refill it (`d := r.door` then `r.door = ...`). There is no destructuring: to split a record into several owned resources, pass it to a function that takes it with `move` and hands each field on in one call at its last use (`relay(socket.input, socket.output)`). Moving two fields out of a `var` holder one after another crashes the C `ms` today, so use the single call.
- **Look `type`s:** a `type` with an `&T` field (e.g., `SortedItem[T]`) is tied to its source and checked against escaping its owner's block or loop iteration (`src/compiler/own/look_stores.c`).

## Closures, interfaces, and promises

- **Closures:** non-escaping closures borrow captures (exclusively if mutated). Escaping closures (returned, stored, or passed to a `move` parameter) own their captures and move them at creation; function types carry `move` parameter positions (`fn(move T)`).
- **Interfaces:** values convert implicitly when own methods match the interface signature (including `var`, `move`, and `hold` modes). Converting a borrowed value to a non-mutating interface builds an interface view (`iface.borrow`) without copying; mutating (`var fn`) interfaces copy when converted from a borrow.
- **Promises and other resources built from a callback:** a closure passed to a `move` parameter of a call whose result is a resource (`promise(move entry)`) is held by that result. It reads its captures read-only (`fn var` calls on captures are rejected) and borrows them while the result stays in its scope; if the result is returned, stored, renamed or moved, the captures move with it.

## Verification

- Ownership and move/borrow diagnostics and execution rules are covered in `tests/lang/` (`tests/lang/ownership/`, `tests/lang/stdlib/`), `tests/diagnostics/`, `make leak-check`, `make count-check`, `make close-matrix`, `make resource-matrix`, and `make ownership-fuzz`.
