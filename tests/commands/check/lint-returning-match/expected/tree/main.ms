fn token(n Int) String {
    return match n {
        1 => "one"
        _ => "many"
    }
}

// ms: allow_effect std.console.write
fn keeps(n Int) String {
    match n {
        1 => return "one"
        _ => {
            print("other")
            return "many"
        }
    }
}

