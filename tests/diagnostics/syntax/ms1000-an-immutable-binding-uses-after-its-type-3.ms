// conform: tags=diagnostics
// conform: phase=check
values List[Int] = []
    var fill = 0
    while fill < 100 {
        if flag {
            values.append(fill)
        }
        fill += 1
    }
// expect-error: MS1000 3:18-3:19 expected ':=', found '='
