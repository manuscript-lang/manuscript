[Wiki](../index.md) › [Tooling and docs](index.md)

# Recovered navigation needs local header ranges

Verified: a malformed neighbor can prevent whole-document lexing while recovery still checks later declarations. Falling back to the declaration keyword then indexes the wrong bytes as its name: hover misses the name and outline selection is empty. The occurrence index takes a declared name's bytes from the parser (`MsDecl.name_pos`, `MsMethod.pos`, `MsArmBinding.pos`), never from a text scan; document symbols and signature labels still use the local header lookup in `src/lsp/` with checked names and original offsets.

Apply when: changing recovered editor navigation or declaration selection ranges.
Evidence: header lookup; navigation and outline regressions.
Verify: declarations following an unmatched opener, rejected character, or unterminated string retain exact name ranges with LF/CRLF.
