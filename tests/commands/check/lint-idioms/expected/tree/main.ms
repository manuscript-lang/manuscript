LINES := "one\ntwo\nthree"

fn first_line() String {
    return LINES.lines().first().clone() or ""
}

fn attrs() UInt32 {
    return 2172649472.to_uint32() or 0
}

fn typed() UInt32 {
    attr UInt32 := 2172649472
    return attr
}

fn double(x Int) Int {
    return x * 2
}

fn twice(x Int) Int {
    return double(x)
}

export fn exported_twice(x Int) Int {
    return double(x)
}

fn main() Void {
    print(first_line())
    print(attrs())
    print(typed())
    print(twice(2))
    print(exported_twice(2))
    print(coerces(1))
    print(supplies(1))
    print(ping(1))
    shadow("a")
    helper()
}

fn maybe(x Int?) Int? {
    return x
}

fn coerces(x Int) Int? {
    return maybe(x)
}

fn defaulted(x Int, y Int = 2) Int {
    return x + y
}

fn supplies(x Int) Int {
    return defaulted(x)
}

fn ping(x Int) Int {
    return pong(x)
}

fn pong(x Int) Int {
    return ping(x)
}

fn shadow(LINES String) Void {
    print(LINES.lines().length())
}

// Internal: only for the zip writer.
fn helper() Void {
    print("x")
}
