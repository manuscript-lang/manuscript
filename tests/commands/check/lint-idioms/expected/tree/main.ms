LINES := "one\ntwo\nthree"

fn first_line() String {
    return LINES.lines().first() or ""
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
}
