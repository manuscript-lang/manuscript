# A failing line is left out of the delimiter count

C's lexer ignores a line that fails to lex when it counts delimiters, so a later stray `}` is an "unmatched closing delimiter" of its own chunk and is reported too. `Lexer.resync` (`tools/ms1/syntax/src/lexer.ms`) now skips what the rest of a failing line opens and closes among itself; only a closer that matches an opener of an earlier line still closes it (`${0:return}` in a snippet no longer closes the `{` of the header above).
