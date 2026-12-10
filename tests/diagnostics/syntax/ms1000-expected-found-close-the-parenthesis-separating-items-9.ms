// conform: tags=diagnostics
// conform: phase=check
encode fn(&data: Bytes, level: Int, max_bytes: Int?) Bytes! = CompressionFormat.Gzip.compress
    encode("".to_bytes())
// expect-error: MS1000 3:16-3:17 expected ')', found ':'; close the parenthesis, separating items with commas
