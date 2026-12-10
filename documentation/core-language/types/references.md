+++
title = "Mutation and references"
weight = 5
+++

# Mutation and references

Manuscript manages heap values through single ownership and lexical borrows, with no garbage collector and no named lifetime parameters.

## How memory works

Numbers, booleans and other primitives (`Int`, `Float`, `Bool`, `Void`, enums without payloads) copy freely, and `.clone()` on one returns the same value.

Everything else, including strings, types, lists and maps, has exactly one owner: a binding, a field, or a slot in another value. Scope exit releases values still owned there. Such a value is handed around by borrowing until you put it somewhere that must own it:

- `b := a` and `f(a)` *borrow*: `b` and `f` read `a` in place, and `a` is still yours afterwards. `var b = a` borrows exclusively, and so does passing `a` to a `var` parameter, so changes reach `a`. The call writes `f(a)` either way (`f(var a)` is a parse error): the callee's signature says which, as it does for `move`.
- Storing a value in a field or a collection, returning a new value, or binding it at its last use *moves* it. After a move the old name is dead and the new owner frees it.
- `.clone()` is the only way to copy. Write it when you want an independent value that outlives or diverges from the original. Borrowing lets a function work with existing data without a deep copy.

The compiler checks that borrows do not outlive their owners. While a borrow lives, the owner cannot change or be reassigned, and the borrow cannot escape the owner's lifetime. Clone when a new owner needs to keep the data independently.

A function that returns a part of an argument says so in its signature: `hold` before the argument the result keeps using, and `&` before the result type. Wrapping a borrowed part in `nullable` or `Result`, or forwarding a borrowed error with `?`, preserves that borrow, and the caller keeps the owner available while it uses the result. See the [ownership rules](../../contributing/ownership-rules.md) for the compiler contract.

## Borrowing

A borrow is a handle to a value that another binding owns. Until the borrow's last use there may be many readers or one writer. Binding a place borrows it without a marker: `x := a.b` is a shared borrow and `var x = a.b` is an exclusive one. A loop variable and a match payload borrow the same way.

- A function can return a borrowed part of a parameter or receiver: `fn hold Box.list() &List[Int] { return self.items }`. The result is the address of that part. `xs := b.list()` reads it. `var xs = b.list()` names it, so `xs.append(1)` changes `b.items`; `b` must then be `var` where the binding is made, as it must to call a `var` method on it, and `b` is borrowed exclusively until the last use of `xs`.
  - Three kinds of `&` result are a value that holds the address, so they can be read but not changed in place: `&String` and `&Bytes` (an address and a length), an interface (an address and its methods), and the result of a function value or a declaration with no body. Change those through their owner. An interface operation written `&T` returns the address of the part, as a function does.
  - A `&` result must be a part the function can point at: a field or entry of a `hold` argument, or the result of a named function or method that returns `&`. Reading it out of a value that only carries a borrow (`entry := m.floor(k)` then `return entry.key`) is an error.
  - A result without `&` is a new value, so a body that returns a part of any argument, held or not, without `.clone()` is an error: write `&` on the result for a held argument, or add `hold` and `&` for one that is not held.
<!-- manuscript-example: {"mode":"check"} -->
```manuscript
type Box {
    items List[Int]
}

fn hold Box.list() &List[Int] {
    return self.items
}

fn grow(var b &Box) UInt {
    var xs = b.list()
    xs.append(1)
    return b.items.length()
}
```
`grow` returns the new length: `xs` is `b.items`, reached through `list`. Without `var` on `b` the append is an error that names `b`. `var xs = b.list().clone()` gives `xs` its own list to change.

The standard library writes the same marks: `List.first`, `List.last`, and `Map.get` borrow their element.

- `x := m.get(k)` keeps `m` unchangeable until `x` is last used, and `x := m[k]` borrows the entry directly (faulting when the key is missing).
- `var x = m[k]` borrows the entry exclusively so you can change it in place.
- Bind a borrowed optional resource or function value with `v := x` and test `if v != null` to read it without moving it out of its container.

## Moving into a function

A signature says how a function treats each argument, and the body is checked against it; a caller never reads the body. A parameter takes its argument: `item Item` moves it, and the caller's name is dead after the call. Write `&` to borrow instead: `item &Item` reads the argument in place and the caller keeps it. `var item &Item` changes it in place, and `hold item &Item` says the result keeps using it. A plain value (`Int`, `Float`, `Bool`, a payload-free enum) copies, so it takes no `&`. Passing a value where a `&T` is expected is fine; passing a borrow where the callee takes ownership is an error, so a function that only has a borrow must be written with a `&` parameter, or keep `.clone()` of it. `move` is spelled only on a method that consumes its receiver (`fn move Item.close()`), on a callback parameter that the callee stores or returns, and on a bundled `extern fn` parameter:

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
type Item {
    name String
}

interface Sink {
    fn add(item Item) UInt
}

type Log {
    count Int
}

fn Log.add(item Item) UInt {
    return item.name.length()
}

fn send(s &Sink, item Item) UInt {
    return s.add(item)
}
```

- `name Type` says the callee takes the argument; `name &Type` borrows it; `fn move Type.name` takes the receiver (`move fn name` in an interface). A caller writes nothing: the argument moves at its last use, and using it afterwards is an error.
- A by-value parameter the body only reads is dropped when the body ends.
- A type meets an interface operation only when its method writes `&` exactly where the operation does, as with `var` parameters.
- A function type carries `&`, `hold` and `var` for its own parameters and result: `fn(Item) Int` (takes it) and `fn(&Item) Int` (borrows it) are different types, and an anonymous function takes its modes from the expected type. A parameter of function type borrows its callback (the callee calls it without storing or returning it); a callee that stores or returns a callback writes `move` on that parameter (so closures passed there own their captures, while top-level functions pass freely to either). `&fn` does not exist, so function-typed parameters take no `hold`.
- The standard collections declare what they keep: `fn var List[T].append(value T)`, `Map.add(key T, value U)`, `fn move BytesBuilder.build()`. A method value has the same modes as the call, so `xs.append` is a `fn(T) Void` and `append(name)` takes `name` just as `xs.append(name)` does.
- A result is a new value unless the signature writes `hold` and `&`. An implementation meets an interface operation only when it writes `hold` and `&` exactly where the operation does.
- `move` and `var` do not combine on one parameter.

## Reassignment

- A `:=` binding cannot be reassigned, and neither can a resource held in one.
- Reassigning an owning `var` drops its previous value and closes any resources it held. Scope-end cleanup then closes its final value. Closing early with `close()` moves the value, so scope end has nothing left to close. See [scope-end cleanup](../cleanup/scopes.md).
- A live borrow prevents reassignment.
- Every binding is initialized at declaration, and an outer `var` keeps its declared type.
- Non-escaping closures borrow their captures. Escaping closures own them, so a function moves a parameter that an escaping closure captures; the caller passes `.clone()` to keep the value.
- Borrowed roots cannot be changed or moved while the borrow is live.

See [bindings](../basics/bindings.md), [closure captures](../functions/function-values-and-closures.md), and [scope-end cleanup](../cleanup/scopes.md).

## Index assignment

`place[key] = value` is a call of the type's `set` (a Map's `add`). The checker takes the key at the store, after `value` has run, so `value` may read `key`: `counts[key] = counts.get_or(key, 0) + 1` and `sizes[k] = k.length()` are accepted.

`value` may only read `key`; it cannot move or change it (`m[k] = bump(k)` is rejected when `bump` takes `var k`). After the store, `key` cannot be used unless it is a scalar or the store used a `.clone()` of it.

## Data copies

`.clone()` is a deep copy of nested values. Opaque handles and function values have no clone and are never copied, and a value that holds one is not `Clonable` either. See [mutation and cloning](named-types.md#mutation-and-cloning).

## Sharing a value

There is no shared mutable value. A value has one owner; a promise reads what it captures, and changes travel as messages over a `pipe` to the owner. See [concurrent tasks](../concurrency/_index.md).

## References inside other values

Fields and collection slots own their values. Moving a resource into one transfers the cleanup duty to the holder. At scope end, a holder closes the resources it owns, including nested parts. Its own `Closeable.close`, if present, runs before its parts. See [the close-order table](../cleanup/closeable.md#types-and-collections-close-what-they-hold).

A borrow of a resource field keeps the holder available and prevents closing or changing it while that borrow is still used. Moving one field out transfers only that field; the resource fields left behind are still closed. A resource field of a mutable holder moves out only when the next statement refills it (`part := holder.field`, then `holder.field = ...`); otherwise move the whole holder.

## Borrows stored in other values

`&T` written inside a type is a stored borrow: a pointer to a `T` that something else owns. `List[&Big]` is a list of borrows, a field `big &Big` is a borrowed field, and neither is a copy. Storing a value where `&T` is expected borrows it; reading one gives the value behind it.

<!-- manuscript-example: {"mode":"run","stdout":"[2, 9]\n2\n"} -->
```manuscript
type Big {
    name String
    items List[Int]
}

fn all(hold bigs &List[Big]) List[&Big] {
    var out List[&Big] = []
    for big in bigs {
        out.append(big)
    }
    return out
}

fn main() Void {
    var bigs = [Big("a", [1]), Big("b", [2])]
    var refs = all(bigs)
    refs[1].items.append(9)
    print(bigs[1].items)
    print(refs.clone().length())
}
```
It prints `[2, 9]` and `2`: the append through `refs[1]` changed `bigs[1]`.

- **Two types.** `List[&Big]` is not `List[Big]`, and nothing converts one to the other. `refs.clone()` is the deep copy: a `List[Big]` that owns its values. `Map.keys()` and `Map.values()` return `List[&K]` and `List[&V]`.
- **The owner stays put.** While a holder of borrows is in use, what it borrows cannot be changed, reassigned or moved: `bigs.append(...)` before the last use of `refs` is an error. A holder borrows from the statement that stores the borrow, not from its declaration.
- **The owner outlives the holder.** Storing a borrow of a shorter-lived name, of a temporary (`out.append(Big("x", []))`), or of a closure's parameter is an error.
- **`hold` says a call keeps a borrow.** A function that stores a borrow of a parameter in its result or in a `var` parameter writes that parameter `hold x &T`, as `all` does.
- **Changing through a stored borrow** changes the owner, so the owner must be declared `var` in the same function and nothing else may borrow it at that point. A holder that came in as a parameter only reads.
- **By name only.** A function value cannot say what keeps a borrow, so a function or method that stores one is called by name, and a closure cannot keep or return a borrow of its parameter.
- **Views.** A borrow of text, bytes or an interface value is that value (an address and a length, or an address and its methods), so `List[&String]` is `List[String]`.
- **Nullable borrows** (`refs.first()` is a `&Big?`) are tested with `!= null` and read like the value; `refs.first() or fallback` takes a plain default.

## Memory and open resources

Owned values are dropped deterministically; there is no tracing garbage collector. Releasing a file, socket, or other external resource is separate. Use `close()`, or let the scope that owns the resource close it.

A borrow keeps its owner available until the borrow ends, but it does not extend the lifetime of the external resource. `close()` is a `move` method, so it takes the resource like any move: the name is moved afterwards. A borrow takes on no cleanup duty; an owning closure or promise does take on the duties of the resources it owns.

## Returning a resource

A factory returns an open resource by moving it to the caller. Returning a locally owned resource transfers its cleanup duty; the factory does not close the moved value on its way out. A resource left owned by a local binding closes when that scope ends. A borrow cannot escape a local owner that is about to close.

A use after `close()` is a use after move, a compile error. A handle another owner still holds, such as a clone of a file handle, returns its closed-state error after it is closed.

See [Closeable](../cleanup/closeable.md), [scope-end cleanup](../cleanup/scopes.md), and [closures](../functions/function-values-and-closures.md).
