// conform: tags=testing,tier-core
// conform: phase=check
enum Shape {
    Circle(radius Int)
    Square
}

fn size(shape &Shape) Int {
    if let Circle(radius) = shape { return radius }
    return 0
}

export fn main() Int {
    return size(Square)
}
// expect-error: MS1000 9:12-9:18 expected '{', found name 'Circle'; block headers (fn, if, else, for, while, match, type, enum, interface, test) end with '{' on the same line, and the block closes with '}'
