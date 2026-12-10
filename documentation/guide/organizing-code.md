+++
title = "Organizing code"
weight = 7
+++

# Organizing code

Orders can hold books and subscriptions, and the total should add up either without caring which is which. An `interface` names the behavior you need, and a type meets it by having methods that match.

<!-- manuscript-example: {"mode":"run","stdout":"Cart: 6140 cents\nLargest: 9\n"} -->
```manuscript {filename="catalog.ms"}
interface Priced {
    fn cents() Int
}

type Book {
    title String
    pages Int
}

type Subscription {
    months Int
}

fn Book.cents() Int {
    return 500 + self.pages * 2
}

fn Subscription.cents() Int {
    return self.months * 900
}

fn total(items &List[Priced]) Int {
    var sum = 0
    for item in items {
        sum += item.cents()
    }
    return sum
}

fn largest[T Clonable](items &List[T], score fn(&T) Int) T? {
    var best T? = null
    var best_score = 0

    for item in items {
        value := score(item)

        if best == null or value > best_score {
            best_score = value
            best = item.clone()
        }
    }

    return best
}

fn main() Void {
    items List[Priced] := [Book("Manuscript", 120), Subscription(6)]
    print(f"Cart: {total(items)} cents")

    top := largest([3, 9, 4], n => n)
    print(f"Largest: {top or 0}")
}
```

```text
Cart: 6140 cents
Largest: 9
```

## What to notice

- `interface Priced` declares one method. `Book.cents` is where `Book` provides it; nothing else declares that `Book` is `Priced`. Methods never go inside the `type`.
- `total` takes a `List[Priced]` and works with any mix of types that implement the interface. It depends on behavior, not on a concrete type.
- `largest[T Clonable]` is generic: it works for any `T` that meets its bound, and the compiler checks the bound at every call. `Clonable` is a bound that says "this type can be cloned with `.clone()`". Without it the compiler refuses `item.clone()`, because a generic body cannot assume every type has a `clone`.
- `largest` returns `Int?` because an empty list has no largest element; `top or 0` supplies a fallback for `null`.
- There is no `any` and no cast. If you need to handle unknown JSON, use `JsonValue`.

## Files are modules

Each `.ms` file is a module and `export` marks what other files can import. Standard APIs come from `@std/...` and your own code from a relative path:

<!-- manuscript-example: {"mode":"fragment"} -->
```manuscript
import line_total from "./pricing.ms"
```

Everything else stays private to its file.

**Next:** [Testing and shipping](testing-and-shipping.md). **Exact rules:** [Contracts and interfaces](../core-language/types/contracts.md), [Generics](../core-language/types/generics.md), [Modules](../core-language/modules/_index.md).
