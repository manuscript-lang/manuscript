// conform: tags=diagnostics
// conform: phase=check
fn use[ListEntry](value &ListE|) Void => void
// expect-error: MS1000 3:31-3:32 expected ')', found '|'; close the parenthesis, separating items with commas
