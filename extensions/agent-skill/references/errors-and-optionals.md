# Errors and optionals

`T?` is a nullable: a plain `T` converts, `null` is absent, there is no `some(...)`. A nullable has no methods; test it with `x == null` / `x != null` (afterwards an immutable `x` reads as its payload, and a `x == null` test that returns leaves it present for the rest of the block), give a fallback with `x or d`, and turn it into a Result with `ok_or(x, Error("what"))`. `if v := x { ... }` unwraps a Result, not a nullable. Postfix `?` unwraps a Result or a nullable and leaves the function on error or absence (`return null`, or just return in a `Void` function), so `a?.field` is `(a?).field` and needs a nullable, `Void`, or Result return that matches the operand. `m.get(k) or d` is `m.get_or(k, d)`.

`T!` is a `T` or an `Error`. The failure is always `Error`: no other type may follow the `!`, and there is no `Result[...]` spelling. Return `ok(value)` or `error(Error("what"))`, never `Result.ok(..)`; a lone binding names its type, `r Int! := error(cause)`; a `Void!` function may fall off the end. Error is a record: `Error("message", kind: "EINVAL")`; read `.message`.

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
fn parse(text &String) Int! {
    return ok_or(text.parse_int(), Error("expected an integer"))
}

fn twice(text &String) Int! {
    value := parse(text)?
    return ok(value * 2)
}

fn main() Int {
    good := twice("21")

    if value := good {
        if value != 42 { return 1 }
    } else {
        return 2
    }

    bad := parse("bad")

    if _ := bad {
        return 3
    } else {
        if bad.err().message != "expected an integer" { return 4 }
    }

    return 0
}
```

`r?` extracts success or returns the error; the enclosing function must return a Result. `if x := r { ... }` handles success only. Add else for failure; there `.err()` yields the error directly, not nullable. Calling `.err()` on success faults. `.err()` and `.get()` borrow the Result: use the error in place, or `.clone()` to keep it.

A nullable `.map(f)` does not exist; a Result's `.map`, `.map_error`, `.and_then` and `.get_or` take the Result, so `.clone()` one you still need. Never accidentally drop a Result. Panic and `get()` on an error fault; they are not catchable Results.

There are no custom error types. Tell failures apart by `kind`: export your own kinds as constants and put extra context in `details`. `?` works in any function that returns a result, and a `test` block is one. `Error.kind` is `String?` and any string works as a kind (`"EINVAL"`, `"ENOENT"`, `"ETIMEDOUT"`, `"ECANCELED"`): compare in place, `e.kind == "ENOENT"`.

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
import wrap_error from "@std/core.ms"

export LIBRARY_CLOSED := "ELIBCLOSED"

fn find(id Int) String! {
    if id < 0 { return error(Error("the library is closed", kind: LIBRARY_CLOSED)) }
    if id > 9 { return error(Error(f"no book {id}", kind: "ENOENT", details: {"id": id.to_string()})) }
    return ok(f"book {id}")
}

fn describe(id Int) String {
    found := find(id)
    if found.is_ok() { return found.get() }
    if found.err().kind == LIBRARY_CLOSED { return "closed" }

    return found.err().message.clone()
}

fn title(id Int) String! {
    return find(id).map_error(e => wrap_error("find title", e))
}

fn first_even(xs &List[Int]) Int? {
    for x in xs {
        if x % 2 == 0 { return x }
    }
    return null
}

fn doubled_first_even(xs &List[Int]) Int? {
    n := first_even(xs)?
    return n * 2
}

fn is_missing(e &Error) Bool => e.kind == "ENOENT"

fn main() Void! {
    print(title(3)?)
    r := title(42)
    if r.is_error() {
        print(r.err().message)
        print(is_missing(r.err()))
    }
    print(doubled_first_even([1, 4]) or -1)
    ok_value := ok_or(first_even([1]), Error("no even number"))
    if value := ok_value {
        print(value)
    } else {
        print(ok_value.err().message)
    }
    even := first_even([2])
    if even != null {
        print(even)
    }
}
```

In a test check outcomes with `expect_ok(r)?`, `expect_error(r)?` (returns the cause), `expect_value(x)?`, `expect_null(x)?`, `expect_true(r.is_error())?`, `expect_contains(text, part)?` from `@std/test/test.ms`. `r.err()` borrows the `Error`: compare `r.err().kind` or `r.err().message` with `expect_equal`. Add context with `wrap_error("read config", cause)` from `@std/core.ms`.
