# Types and functions

Declare parameter/return types, with a space and no colon: `fn f(value Int, offset Int = 1) Int { ... }`. Call labels are optional: `f(2, offset: 3)`. Generics follow the name. Callback type: `fn(Int) Int` (no parameter names, and no `hold` or `&` on a function-typed parameter; use `move` only when the callee stores or returns the callback); closures: `x => x + 1` where the type is known, `fn(x Int) Int => x + 1` typed, `x => { ... }` with a block. Names of one type may share it, and a mode before the row covers the whole row: `width, height Int`, `hold left, right &T`, `var a, b &List[Int]`. A one-expression body is `=>`; a longer one is a braced block with `return`.

How a parameter is used is part of the signature: `p T` takes ownership, `p &T` borrows, `var p &T` changes in place. A result that is part of an argument writes `hold` before that argument (`fn hold` for the receiver) and `&` before the result type, with no space: `fn hold User.name() &String`.

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
interface Apply {
    fn apply(value Int) Int
}

type Offset {
    delta Int
}

fn Offset.apply(value Int) Int {
    return value + self.delta
}

fn use(value Int, operation &Apply) Int {
    return operation.apply(value)
}

fn identity[T](value T) T => value

enum Choice {
    Empty
    Number(value Int)
}

fn number(choice Choice) Int {
    return match choice {
        Empty => 0
        Number(value) => value
    }
}

fn main() Int {
    chosen := Choice.Number(identity(40))
    if use(number(chosen), Offset(2)) == 42 { return 0 }

    return 1
}
```

Receiver methods satisfy interfaces by shape: names, parameter types, modes (`var`, `move`, `hold`) and return types must match. A read-only receiver method may satisfy a mutable receiver operation. Declare methods at module scope; there are no `impl` blocks.

Enum cases need no `case` keyword. Construct `Choice.Empty` or `Choice.Number(40)`. Match exhaustively; `_ =>` handles the remainder. Keep matches flat.

Generic operations need bounds written after the name, such as `T Clonable` for `.clone()` of a T. Not every type is cloneable. A function that only returns an element of its argument needs no `Clonable`: `fn pick[T](hold items &List[T], i Int) &T`.

A generic type takes its parameter after the name and its methods repeat it: `type Repository[T] { ... }` with `items List[T] = []`, built `Repository[Book]()`. A method names one receiver argument per type parameter: `fn Lru[K, V].size() Int { ... }`. A method that calls an interface member on `T` states the bound on the receiver: `fn var Repository[T Searchable].add(item T) Void { ... }`. Combine bounds with `&` (spaces kept): `T Searchable & Clonable`. `fn var` belongs to methods only; a free function takes `var` on the parameter: `fn transfer(var from &Account)`. An implementation meets an interface operation only when it writes `var`, `move`, `hold` and `&` exactly where the operation does. There are no static methods or constructors: build a record by calling the type, or write a free function such as `new_store()`.

Required fields and parameters come before optional (defaulted) ones. A function without a result type is an error: write `Void`. Functions are called as `f(x)`, never `x.f()`; only methods declared with a receiver use dot syntax. Bool and enums have no `compare`: order them with a small rank function. Enums read and write JSON as the case name (`"High"`).

`List[Txn]` does not convert to `List[Auditable]` (lists are invariant): write `fn report[T Auditable](items List[T])`. Integers have bit operators `& | ^ ~ << >> >>>` (`&` is not `and`; there is no `&&` or `||`). A String from character codes is `from_scalars(List[Int])?` (a Result) in `@std/string.ms`; upper-casing is `upper()`.
