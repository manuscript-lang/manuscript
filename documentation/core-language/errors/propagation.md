+++
title = "Error propagation with ?"
weight = 2
+++

# Error propagation with ?

A postfix `expression?` unwraps `ok`; on `error` it returns that error from the enclosing function, which must return a result. Because it is written after the call, nested calls need no leading keyword.

The following continues the `discount` declaration in [expected failures](results.md):

<!-- manuscript-example: {"mode":"fragment","context":"import Decimal from \"@std/math/decimal.ms\"\n\nfn discount(price Decimal, percent Decimal) Decimal! {\n    return ok(price)\n}","given":[]} -->
```manuscript
fn discounted_label(price, percent Decimal) String! {
    value := discount(price, percent)?
    return ok(f"Discounted price: {value}")
}
```

## `?` on Results and Nullables

- `?` applies to a Result or a nullable. On a Result it returns the error; on an [nullable](../types/optionals.md#unwrapping-with-) it returns `null` (or just returns, from a `Void` function) when the value is absent.
- A function cannot mix the two: a Result needs a Result return, a nullable needs a nullable or `Void` return.
- `load()?.name` is `(load()?).name`: unwrap, then read `name`. There is no `?.` operator.
- `?` does not repeat: `f()??` is rejected.
- `place[key]?` is the in-place borrow in an `if var` head, not propagation.

## Success and failure paths

On `ok`, `value` holds the `Decimal`. On `error`, the function returns that error immediately. Success types may differ (decimal versus text); the error is passed up unchanged.

`Void!` can be propagated as a statement. Save this complete test as `ready_test.ms` and run `ms test ready_test.ms`:

<!-- manuscript-example: {"mode":"test"} -->
```manuscript
import expect_equal from "@std/test/test.ms"

fn prepare() Void! => ok()

fn ready_label() String! {
    prepare()?
    return ok("ready")
}

test "prepare before returning a label" {
    expect_equal(ready_label()?, "ready")?
}
```

```text
1 tests, 0 failed
```

Standalone `call()?` requires a `Void` success. Otherwise bind it (`name := call()?`) or `return call()?`.

Omitting `?` discards the Result, which the checker rejects. To ignore it deliberately, use [`void`](results.md#discarding-a-result).

## Where `?` is allowed

Every result fails with an `Error`, so `?` on a `T!` works in any function that returns a `U!`.

- The original error and its fields pass through unchanged. To change it on the way, use [`map_error`](results.md#adding-context-to-an-error).
- The operand is evaluated once. `operation()? + 1` means `(operation()?) + 1`.
- Inside an anonymous function, `?` returns from that function.

The compiler rejects `?` when:

- its expression is not a Result or a nullable;
- the enclosing function or test returns Void and the operand is a Result (a `Void` function may use `?` on a nullable);
- the operand is a nullable and the function returns neither a nullable nor `Void` (a test returns a Result, so `?` in a test applies to Results only).

See [type compatibility](../types/compatibility.md).

## Cleanup and cancellation

`?` does not catch faults or parent cancellation. A propagated error is a return path and performs [lexical cleanup](../cleanup/_index.md) for scopes it leaves.
