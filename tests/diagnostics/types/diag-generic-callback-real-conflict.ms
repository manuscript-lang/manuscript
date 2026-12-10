// conform: tags=diagnostics,closures,generics,tier-core
// conform: phase=check
// conform: origin=ms-check/tests/messages.rs
fn source(value &String) UInt => value.length()

fn apply[T](callback fn(&T) UInt, value &T) UInt => callback(value)

fn exercise() UInt => apply(source, 3)
// expect-error: MS3001 8:37 expected String, found Int (in argument 'value' of apply); Int does not convert to String implicitly; interpolate it into text, e.g. f"{value}"
// expect-fix: 8:37-8:38 "\"3\""
