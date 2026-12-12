// conform: tags=diagnostics
// conform: phase=check
type Key%d {
    value: Int
}
impl Tag for Key%d {
    fn tag() Int => self.value
}
// expect-error: MS1000 3:9-3:10 expected '{', found '%'; block headers (fn, if, else, for, while, match, type, enum, interface, test) end with '{' on the same line, and the block closes with '}'
// expect-error: MS1000 6:1-6:5 expected a module declaration or import, found name 'impl'; top level holds only import, constants (NAME := value), fn, type, enum, interface, and test (optionally prefixed by export), so put statements inside a fn
