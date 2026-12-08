// conform: tags=formatter,parser,tier-core
// conform: phase=parse
// conform: origin=bitwise operators: a wrapped line that starts with `&`
fn pick(word, shift, bits Int) Int {
    return ((word_aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa >>> shift_bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb) & ((1 << bits) - 1))
}
// expect-format: rewritten
// expect-formatted: fn pick(word, shift, bits Int) Int {
// expect-formatted: \treturn (
// expect-formatted: \t\t(
// expect-formatted: \t\t\tword_aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
// expect-formatted: \t\t\t>>> shift_bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb
// expect-formatted: \t\t)
// expect-formatted: \t\t& ((1 << bits) - 1)
// expect-formatted: \t)
// expect-formatted: }
