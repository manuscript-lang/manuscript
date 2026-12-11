+++
title = "Expected failures with Result"
weight = 1
+++

# Expected failures with Result

Write `T!` for an operation that succeeds with a `T` or fails with an expected error. The failure is always the prelude type [`Error`](#the-error-type); there is no custom error type. `ok`, `error`, and `Error` are in the prelude.

Return `ok(value: ...)` for success and `error(cause: ...)` for failure. Both are ordinary values, and they take their type from where they go; a binding with nothing else to go by names it: `r Int! := error(cause)`. A caller can test the Result with `is_error()`, read the success value with `if v := x`, or pass the error on with `?`. Validate runtime input with ordinary conditions before doing the work.

## Validate a value and show the outcome

Save this as `quantity.ms` and run `ms run quantity.ms`:

<!-- manuscript-example: {"mode":"run","stdout":"Quantity: 3\nQuantity must be positive\n"} -->
```manuscript
fn quantity(value Int) Int! {
    if value <= 0 {
        return error(Error("Quantity must be positive", kind: "EINVAL"))
    }
    return ok(value)
}

fn show(value Int) Void {
    outcome := quantity(value)

    if outcome.is_error() {
        print(outcome.err().message)
        return
    }

    print(f"Quantity: {outcome.get()}")
}

fn main() Void {
    show(3)
    show(0)
}
```

```text
Quantity: 3
Quantity must be positive
```

Both calls return normally. The second returns an error value, and `show` chooses how to present it. Use [`?`](propagation.md) when the caller should pass that error on instead.

## The result type is written `T!`

`T!` mirrors `T?` for optionals. It is the only spelling: there is no `Result[...]` type to write, and nothing but `Error` may follow the `!`. `T!Error` says the same as `T!`, so `ms fmt` writes it as `T!`.

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
fn parse_port(text &String) Int! {
    port := ok_or(text.parse_int(), Error("missing port"))?
    return ok(port)
}
```

Suffixes apply left to right: `Int?!` is a result holding an optional `Int`, and `Int!?` is an optional result. A function type needs parentheses first, as with `?`: `(fn() Int)!`.

Every failure is an `Error`, and an `Error` owns everything in it, so a failure never borrows from another value.

## The Error type

`Error` is a plain type with a fixed shape:

<!-- manuscript-example: {"mode":"fragment"} -->
```manuscript
export type Error {
    message String
    kind String? = null
    details Map[String, String] = Map[String, String]()
}
```

- `message` is the text to show a person.
- `kind` is an optional short code a caller can branch on. It is `null` (the default) when no code fits. The standard library uses POSIX errno names such as `"ENOENT"` (not found), `"EEXIST"`, `"EACCES"`, `"EINVAL"` (invalid input), `"EBADMSG"` (malformed data), `"EOVERFLOW"` (limit exceeded), `"ERANGE"`, `"ENOTSUP"`, `"EBADF"` (closed), `"EIO"`, `"EAGAIN"`, `"EBUSY"`, `"ETIMEDOUT"`, and `"ECANCELED"`; the full list is in the `Error` declaration.
  Your own code may use any string, preferably with its own prefix such as `"EQUOTA"`. A literal, or any string of at most 15 bytes, never allocates.
- `details` holds extra named context as text, such as a path or a line number.

Build one by calling `Error(...)`. There is no separate constructor function and no namespace.

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
fn find_user(id Int) String! {
    if id < 0 {
        return error(Error("negative id", kind: "EINVAL"))
    }
    return error(Error("no such user", kind: "ENOENT", details: {"id": id.to_string()}))
}

fn describe(id Int) String {
    outcome := find_user(id)
    if outcome.is_ok() { return outcome.get() }
    if outcome.err().kind == "ENOENT" { return f"missing {outcome.err().details["id"]}" }

    return outcome.err().message.clone()
}
```

Standard-library failures are `Error` values too: branch on `kind`, read `details`, and do not import a per-module error type. Two errors are equal when their three fields are equal.

## Telling failures apart

Callers branch on `kind`. Give a failure of your own a kind with its own prefix, and export the kind as a constant so callers do not retype the string:

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
import Decimal from "@std/math/decimal.ms"

export INVALID_PRICE := "EPRICE"
export INVALID_PERCENT := "EPERCENT"

fn discount(price, percent Decimal) Decimal! {
    if price < 0d {
        return error(Error("price is negative", kind: INVALID_PRICE))
    }
    if percent < 0d or percent > 100d {
        return error(Error("percent is outside 0 to 100", kind: INVALID_PERCENT))
    }

    return ok(price * (1d - percent / 100d))
}

fn discount_message(price, percent Decimal) String {
    outcome := discount(price, percent)
    if value := outcome { return f"Discounted price: {value}" }
    if outcome.err().kind == INVALID_PERCENT { return "Use a percent from 0 to 100." }

    return "Discount could not be calculated."
}
```

When every outcome is expected and the caller must handle each one, that is not a failure: return a plain enum and `match` it. `decode_first` in `@std/data/utf8.ms` returns `Utf8Decode`, with the cases `Scalar`, `InvalidData` and `Incomplete`, for this reason.

## Checking, extracting, and composing

| Method | Behavior |
| --- | --- |
| `is_ok()`, `is_error()` | Test the case, including successful zero, false, or Void values |
| `get() T` | Return the successful payload; on an error, [fault](faults.md) |
| `get_or(default T?) T` | Return the successful payload, or `default` on an error |
| `err() &Error` | Borrow the error; fault on success |
| `into_err() Error` | Take the Result and return its error without a copy, to hand it on: `return error(r.into_err())`; fault on success |
| `get_or_else(create fn(move Error) T) T` | Return the successful payload, or call `create` once with the original error on failure |
| `or_else(create fn(move Error) T!) T!` | Take the Result: keep a success, or hand the error to `create` once and return its Result |
| `map_error(transform fn(move Error) Error) T!` | Take the Result and hand an error to `transform` once; preserve a success unchanged |
| `map[U](transform fn(move T) U) U!` | Take the Result and hand a success to `transform` once; preserve an error unchanged |
| `and_then[U](transform fn(move T) U!) U!` | Take the Result; on success, return the callback's Result; preserve an existing error |

`map` wraps the callback's value in `ok`, even if it is a Result or nullable. The four combinators move their receiver: `.clone()` a Result you still need.

This fragment uses `discount` above:

<!-- manuscript-example: {"mode":"fragment","context":"import Decimal from \"@std/math/decimal.ms\"\n\nfn discount(price Decimal, percent Decimal) Decimal! {\n    return ok(price)\n}","given":[]} -->
```manuscript
price := discount(price: 20d, percent: 10d).get_or(0d)
text := discount(price: 20d, percent: 10d).map(value => value.to_string())
```

Callbacks run sequentially in the caller's context; faults and cancellation propagate normally. `get` faults with `called Result.get() on error` followed by the whole error; use it only when success is established. Routine failures use a fallback, `if v := x`, or `?`.

## Converting success to a nullable

`to_optional() T?` returns the original payload as a present optional, or `null` on error. It does not flatten the payload or turn faults or cancellation into absence.

<!-- manuscript-example: {"mode":"fragment","given":[]} -->
```manuscript
import Decimal from "@std/math/decimal.ms"

fn successful_price(outcome &Decimal!) Decimal? {
    return outcome.to_optional()
}
```

To turn absence into an error, use [`ok_or`](../types/optionals.md#converting-absence-to-a-result).

## Discarding a result

A standalone call such as `discount(price: 20d, percent: 10d)` discards both outcomes, and the checker rejects it, including for `Void!`. Handle it with `if v := x`, `?`, or return it. To ignore it deliberately, put `void` in front:

<!-- manuscript-example: {"mode":"fragment","context":"import Decimal from \"@std/math/decimal.ms\"\n\nfn discount(price Decimal, percent Decimal) Decimal! {\n    return ok(price)\n}","given":[]} -->
```manuscript
void discount(price: 20d, percent: 10d)
```

The initializer still runs and the outcome is dropped unread. Several `void` statements may share a scope. This does not handle an error or stop a fault.

## Adding context to an error

`?` passes the error up unchanged. To change it on the way, use `map_error`:

<!-- manuscript-example: {"mode":"fragment","context":"import Decimal from \"@std/math/decimal.ms\"\n\nfn discount(price Decimal, percent Decimal) Decimal! {\n    return ok(price)\n}","given":[]} -->
```manuscript
import wrap_error from "@std/core.ms"

fn discount_checked(price, percent Decimal) Decimal! {
    return discount(price, percent).map_error(cause => wrap_error("discount", cause))
}
```

`wrap_error(context, cause)` is in `@std/core.ms`: `error(wrap_error("read config", cause))` reports `read config: <cause message>`, keeps the kind and details, and stores the original message in `details["cause"]`. `join_errors(errors)` combines several errors into one `Error` whose message holds theirs, one per line, with a `count` detail (none when the list is empty).

Use [nullable](../types/optionals.md) for absence and [faults](faults.md) for broken invariants.
