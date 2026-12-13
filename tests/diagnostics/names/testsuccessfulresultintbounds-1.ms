// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/result_bounds_test.go:34 TestSuccessfulResultIntBounds
alias := affine
// expect-error: MS2001 4:10 unknown binding affine; run 'ms search affine' to look up stdlib or project symbols
