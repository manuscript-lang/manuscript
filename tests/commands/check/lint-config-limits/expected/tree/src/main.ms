fn busy(a Int, b Int, c Int) Int {
  var t = 0
  for i in 0..a {
    if i > b and i < c {
      for j in 0..b {
        if j > 1 {
          t += j
        } else {
          t -= 1
        }
      }
    }
  }
  return t
}

// ms: allow MSL138 state machine kept whole
fn long(a Int) Int {
  x := a + 1
  y := x + 1
  z := y + 1
  w := z + 1
  v := w + 1
  u := v + 1
  return u + 1
}

// ms: allow MSL139
fn two(a Int, b Int, c Int) Int {
  return a + b + c
}

fn main() Int {
  print(busy(1, 2, 3) + long(1) + two(1, 2, 3))
  return 0
}
