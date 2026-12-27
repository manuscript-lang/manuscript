+++
title = "Pattern matching"
weight = 3
+++

# Pattern matching

`match` handles each case of an enum type and names the case's data. Use it for your own enums and interface values. For Nullables and Results, use `if x != null`, `or`, `if v := result`, or `?` as described [below](#nullable-and-result-values).

`match` is an expression: it can initialize a binding, be an argument, or stand alone with its result discarded. The scrutinee evaluates once and only the selected arm runs. Save this complete example as `payment.ms` and run `ms run payment.ms`:

<!-- manuscript-example: {"mode":"run","stdout":"Paid: receipt-42\n"} -->
```manuscript
enum Payment {
    Paid(receipt String)
    Declined(reason String)
    Pending(reference String)
}

fn describe(payment &Payment) String {
    match payment {
        Paid(receipt) => {
            return f"Paid: {receipt}"
        }
        Declined(reason) => {
            return f"Declined: {reason}"
        }
        Pending(reference) => {
            return f"Pending: {reference}"
        }
    }
}

fn main() Void {
    print(describe(Payment.Paid("receipt-42")))
}
```

```text
Paid: receipt-42
```

Each arm handles one case (or several cases combined with `|`) and gives its payload a local name. A newly added case needs an arm unless the match has a wildcard. Guards and nested case patterns are rejected; use another statement after binding the payload. Literal and range arms are described in [matching literals and ranges](#matching-literals).

## Keep match flow flat

Nested `match` is an anti-pattern. Use early returns, propagate errors with `?`, narrow Nullables with `if x != null` or `or`, or call a small helper (the interface handler below shows a helper).

- `ms check --only lint` reports **MSL107** at each inner match, including inside inline callbacks. Helpers and sequential matches are fine. The type checker still accepts nesting; this is style only.
- A nullable has no `some` pattern: the present arm is a bare lowercase name beside `null =>` (`v =>` binds the payload). A two-arm payload/`null` match is **MSL108**. Use `if x != null` or `x or fallback` ([Nullables](../types/optionals.md)).

Matching a `Result` with only `ok` and `error` arms is flagged the same way as advisory **MSL109**. Use `?`, `if value := result { ... }` with `} else {`, or a Result method such as `get_or(default)`, `is_error`, or `err`.

## Matching literals and ranges {#matching-literals}

A `match` on any integer type (`Int`, `UInt8`, `Int32`, `UInt64`, and the other fixed-width integers), `String`, or `Bool` takes literal arms: number or byte literals (with an optional `-`), plain text literals, `true`, and `false`. Integer scrutinees also accept literal ranges: half-open `start..end` and inclusive `start..=end`. Combine multiple literals or ranges in one arm with `|`. Arms are tested in order; duplicate values, overlapping ranges, and empty or reversed ranges are compile errors. A final `_` is required unless `true` and `false` are both covered.

<!-- manuscript-example: {"mode":"run","stdout":"digit\nident\nspace\n"} -->
```manuscript
fn classify_byte(b UInt8) String {
    return match b {
        b'0'..=b'9' => "digit"
        b'a'..=b'z' | b'A'..=b'Z' | b'_' => "ident"
        b' ' | b'\t' | b'\r' | b'\n' => "space"
        _ => "other"
    }
}

fn main() Void {
    print(classify_byte(b'7'))
    print(classify_byte(b'Q'))
    print(classify_byte(b'\t'))
}
```

Computed values, interpolated text, non-integer ranges, and `Float` scrutinees are not literal patterns; use `if` and `else if`. Inclusive `..=` is only valid inside `match` patterns; loops and range values use half-open `start..end`.

## Combining cases with `|`

Combine patterns in a single arm with `|`. Every alternative in the arm must bind the exact same set of local names with identical types (field positions may differ, and differing fields can be discarded with `_`). `_` cannot be combined with `|`; put it in its own final `_ =>` arm.

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
enum Expr {
    Add(left Int, right Int)
    Sub(left Int, right Int)
    Neg(value Int)
    Zero
}

fn first_operand(expr &Expr) Int {
    return match expr {
        Add(x, _) | Sub(x, _) | Neg(x) => x
        Zero => 0
    }
}
```

## Arm values

An arm may hold statements then a final expression, which is its value; ending in a statement gives `Void`. Value-producing arms must share a compatible type, taken from the annotation or expected type, or else from the arms themselves. Arms that exit via `return`, `break`, `continue`, or `Never` contribute no value.

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
enum Cents {
    Valid(amount Int)
    Invalid
}

fn total(cents Cents) Int! {
    amount := match cents {
        Valid(value) => {
            value
        }
        Invalid => {
            return error(Error("Invalid amount"))
        }
    }

    return ok(amount)
}
```

`return` exits the enclosing function even from inside another expression, running cleanup; `break` and `continue` target the enclosing loop; an anonymous function has its own return boundary.

Short arms put the value after the arrow (`null => 0`). End an effect-only arm with `void` if its last call returns something else. A standalone match discards its result, so arms need not agree; a used result needs every arm to produce it. An empty arm or block is `void`; there is no `pass`.

## Payload patterns

Payloads bind by position in field order: exactly one identifier or `_` per field, even though constructors use named fields. Nullary cases are a bare name without `()`.

A lone lowercase arm binds a payload only when matching a nullable; on another enum it names a payloadless variant, including a variant that is named in lowercase.

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
enum Position {
    Point(x, y Int)
    Unknown
}

fn horizontal(position Position) Int {
    match position {
        Position.Point(horizontal_value, _) => {
            return horizontal_value
        }
        Position.Unknown => {
            return 0
        }
    }
}
```

- `Point(x: local, y: other) =>` is a parse error; `Point(x) =>` is an arity error. Repeated names are rejected; `_` may repeat.
- Payload bindings and the arm body share a nested scope.
- An unqualified case resolves within the scrutinee's type; a qualified case must belong to that exact type (`Other.Point(...)` never matches `Position`). Constructors resolve per [alternative construction](../types/alternatives.md).
- Payload names always bind fresh. `error(NotFound)` matches every error and does not test for `NotFound`; bind `error(cause)` and pass `cause` to a helper that matches the cases.

`ms check --only lint` reports **MSL106** (a lint error; `ms check --only types` accepts it) when a capitalized payload name coincides with a known case or type name. Use a name like `cause`.

## Exhaustiveness

Arms never fall through, and a missing case is a compile error. `_ =>` is the wildcard: allowed once, last, binds nothing, and covers the remaining cases. Rejected: duplicate or unknown cases (qualified and unqualified spellings of one case are duplicates), an arm after the wildcard, and a wildcard after every case is covered.

<!-- manuscript-example: {"mode":"fragment","context":"enum Payment {\n    Paid(receipt String)\n    Declined(reason String)\n}","given":[]} -->
```manuscript
fn paid(payment &Payment) Bool {
    match payment {
        Paid(_) => {
            return true
        }
        _ => {
            return false
        }
    }
}
```

Adding a case breaks matches without a wildcard; a wildcard absorbs it. Return completeness follows the [function return rules](../functions/declarations-and-calls.md#void-and-never).

## Nullable and Result values

[Nullable](../types/optionals.md) and [Result](../errors/results.md) are enums, but do not match them. Narrow nullables with `if value != null { ... }` or `value or fallback`; handle Results with `?`, `if value := result { ... }`, `get_or(default)`, or `is_error()` with `err()`.

## Interface type patterns {#contract-type-patterns}

An interface value keeps its concrete receiver. `ConcreteType(receiver)` recovers it for a particular type, and `_ =>` handles the rest. This is not a constructor call.

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
interface Shape {
    fn area() Int
}

type Square {
    side Int
}

fn Square.area() Int => return self.side * self.side

fn describe(shape &Shape) String {
    match shape {
        Square(square) => return f"square {square.side}"
        _ => {
            return f"area {shape.area()}"
        }
    }
}
```

- The type is a local or imported nominal type or enum that satisfies the scrutinee's exact interface.
- Give exactly one receiver name or `_`, even for a payloadless enum. The binding has the concrete type. Native opaque receivers fall to the wildcard.
- Generic patterns name the full application: `Boxed[Int](value)` differs from `Boxed[String]`; an in-scope parameter may be an argument (`Boxed[T](value)`). The first arm matching the exact runtime type wins; duplicate patterns are rejected. A pattern cannot name another interface, a bare type parameter, or a single enum case.
- A final wildcard is required because interfaces are open. It binds nothing; use the original value for generic handling.
- The receiver is not copied, and matching adds no cleanup and catches no faults or cancellation. See [interface conversion](../types/contracts.md#interface-conversion).

## Matching resource references

Matching a borrowed value borrows its payloads. Matching an owned value at its last use can move its payloads, which transfers responsibility for their cleanup. Resource parts that are not moved still close. See [mutation and references](../types/references.md).
