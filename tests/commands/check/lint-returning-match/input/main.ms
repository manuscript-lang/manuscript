fn token(n Int) String {
    match n {
        1 => return "one"
        _ => return "many"
    }
}

fn keeps(n Int) String {
    match n {
        1 => return "one"
        _ => {
            print("other")
            return "many"
        }
    }
}

