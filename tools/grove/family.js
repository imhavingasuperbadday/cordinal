const stops = landing.map(vec)
const chicks = [],
  insects = [],
  spray = []
for (let i = 0; i < 2; i++) {
  const g = group(scene),
    face = group(g, 0, 0.025, 0)
  blob(0, 0.006, 0, 0.021, 0.027, 0.025, 0xb67346, 1)
  bake(g)
  blob(0, 0, 0, 0.023, 0.023, 0.023, 0xe3a263, 1)
  blob(0, -0.011, 0.005, 0.021, 0.015, 0.022, 0xf8c484, 1)
  for (let s of [-1, 1]) {
    blob(s * 0.015, 0.003, 0.015, 0.006, 0.006, 0.006, 0x24172a, 1)
    blob(s * 0.016, 0.005, 0.02, 0.0014, 0.0014, 0.0014, 0xffffff)
    twig([s * 0.003, 0.016, 0], [s * 0.008, 0.028, -0.008], 0.007, 0xbb5836, 0.001)
  }
  twig([0, -0.003, 0.018], [0, 0, 0.037], 0.01, 0xffb637, 0.001, 6)
  bake(face)
  const jaw = group(face, 0, -0.006, 0.018)
  twig([0, 0, 0], [0, 0, 0.018], 0.009, 0xe88b20, 0.001, 6)
  bake(jaw)
  chicks.push({ g, face, jaw })
}
const bugs = group(scene)
for (let i = 0; i < 12; i++) {
  let g = group(bugs)
  blob(0, 0, 0, 0.026, 0.023, 0.042, 0x512718, 0)
  blob(0, 0, 0.01, 0.028, 0.024, 0.017, 0xffb32a, 0)
  for (let s of [-1, 1]) blob(0.037 * s, 0.026, 0, 0.042, 0.01, 0.021, 0xfff9d6, 0, s * 0.5)
  bake(g)
  insects.push({ g, id: i, back: 0 })
}
const bathPos = V(2.86, 0.092, 2.96),
  dustPos = V(-2.32, 0.026, 2.05),
  meal = V(0.42, 0.027, 4.54)
blob(dustPos.x, -0.013, dustPos.z, 0.614, 0.031, 0.47, 0xe0ac65, 2)
for (let j = 0; j < 12; j++) {
  let a = (j * tau) / 12
  blob(
    bathPos.x + 0.47 * cos(a),
    0.044,
    bathPos.z + 0.47 * sin(a),
    0.152,
    0.108,
    0.146,
    pick([0x9b8a77, 0xb7a287, 0x838685]),
  )
}
limb(
  [
    [bathPos.x, 0, bathPos.z, 0.48],
    [bathPos.x, 0.093, bathPos.z, 0.461],
  ],
  0x55bfdd,
  22,
)
bake()
for (let j = 0; j < 45; j++) {
  let g = group(scene)
  blob(0, 0, 0, 0.008, 0.014, 0.008, j % 2 ? 0xb6efff : 0xdfb982, 0)
  bake(g)
  spray.push(g)
}
const seedsOnPath = group(scene),
  toy = group(scene)
for (let j = 0; j < 25; j++)
  blob(
    0.13 * cos(j) * rand(),
    0.009,
    0.14 * sin(j) * rand(),
    0.018,
    0.012,
    0.014,
    j % 2 ? 0xe2b154 : 0x4a2920,
  )
bake(seedsOnPath)
seedsOnPath.position.copy(meal)
seedsOnPath.position.y = 0
blob(0, 0, 0, 0.045, 0.045, 0.045, 0xffcf40, 1)
blob(0, 0, 0, 0.046, 0.015, 0.046, 0xe74518, 1)
bake(toy)
toy.visible = false
let ball = null,
  mealLeft = false,
  feedUntil = 0
const flock = [male, mate]
const spot = (i) => stops[i].clone().multiplyScalar(sizeFactor)
for (let b of flock) b.pos.copy(spot(b.at))
function canSing() {
  return !night && male.state === 'perch' && !male.target && !male.hold
}
function Vto(a, b) {
  return b.clone().sub(a)
}
function go(b, kind, p, index = -1) {
  b.target = { kind, p, index }
  b.at = -1
  b.state = 'flight'
  b.air = max(0.05, b.air)
  if (b.vel.length() < 0.5) b.vel.y = 1.32
}
function home(b, i) {
  go(b, 'perch', spot(i), i)
}
function hoverBug(b) {
  const list = insects.filter((o) => o.back < age && o !== b.other?.bug)
  if (!list.length) {
    home(b, b.female ? 2 : 0)
    return
  }
  b.bug = pick(list)
  go(b, 'hunt', b.bug.g.position.clone())
}
function choose(b) {
  b.step++
  if (night) return home(b, b.female ? 3 : 1)
  if (b.hold) return go(b, 'feeding', spot(3).add(V(0.107, 0.003, 0)))
  if (mealLeft && b === male) return go(b, 'eating', meal.clone())
  if (month !== 3 && min(...progress.chicks) < 0.24 && b === mate) return hoverBug(b)
  let choice = (b.step + (b.female ? 3 : 0)) % 8
  if (choice === 1 || choice === 5) {
    if (month !== 3) return hoverBug(b)
  }
  if (choice === 3 || choice === 6) {
    let water = choice === 3 && month !== 3
    return go(b, water ? 'water' : 'dust', water ? bathPos.clone() : dustPos.clone())
  }
  if (choice === 7 || choice === 2) {
    let angle = rnd(0, tau)
    go(b, 'circle', V(5.3 * cos(angle), rnd(2.6, 5.3), 5.3 * sin(angle)))
    b.arc = angle
    b.until = age + 6.6
    return
  }
  home(b, pick([0, 1, 2].filter((i) => i !== b.at && i !== b.other.at)))
}
male.other = mate
mate.other = male
function giveChick() {
  let i = progress.chicks[0] <= progress.chicks[1] ? 0 : 1
  let hungry = progress.chicks[i] < 0.93
  progress.chicks[i] = min(1, progress.chicks[i] + 0.39)
  feedUntil = age + 2
  if (hungry) {
    progress.care++
    progress.fed++
  }
  toast(hungry ? 'Chick ' + (i + 1) + ' ate a meal' : 'Both chicks are full')
  saveGame()
}
function arrive(b) {
  let { kind, index, p } = b.target
  b.at = index
  b.target = null
  b.wait = rnd(4.4, 8.7)
  b.state = kind
  b.vel.setScalar(0)
  if (kind === 'hunt') {
    b.bug.back = age + 13
    b.hold = true
    b.bug = null
    if (b === male) toast('Caught a bug · Taking it to the nest')
    go(b, 'feeding', spot(3).add(V(0.104, 0.002, 0.019)))
    return
  }
  b.pos.copy(p)
  if (kind === 'feeding') {
    b.hold = false
    b.wait = 2.3
    b.root.rotation.y = PI + 0.11
    giveChick()
  } else if (kind === 'eating') {
    b.wait = 2
    mealLeft = false
    if (progress.adult < 0.95) progress.care++
    progress.adult = min(1, progress.adult + 0.49)
    toast('The cardinal ate the seeds')
    saveGame()
  } else if (kind === 'water' || kind === 'dust') b.wait = 4.5
}
function command(kind) {
  if (night) return toast('The family is sleeping. Choose daylight to play.')
  if (paused) return toast('Resume the grove to play')
  if (ball) {
    if (kind === 'catch' && ball.returning) {
      if ((age - ball.start) / ball.span < 0.48) return toast('Wait until the ball gets closer')
      progress.catches++
      progress.care += 0.5
      saveGame()
      toast('Catch · ' + progress.catches + ' returned')
      ball = null
      toy.visible = false
      return
    }
    return toast('Finish the throw first')
  }
  if (kind === 'feed') {
    mealLeft = true
    go(male, 'eating', meal.clone())
    toast('Seeds scattered on the path')
  } else if (kind === 'care') {
    if (min(...progress.chicks) > 0.93) return toast('Both chicks are full')
    male.hold = true
    go(male, 'feeding', spot(3).add(V(0.107, 0.003, 0.018)))
    toast('Bringing food to the nest')
  } else if (kind === 'catch') {
    const from = mode === 3 ? walk.clone() : V(0.15, 1.42, 5.61)
    const dest = male.pos.clone().lerp(from, 0.35)
    dest.y = max(1.85, dest.y)
    const span = max(1.03, min(1.85, from.distanceTo(dest) * 0.24 + 0.58))
    ball = { from, dest, span, start: age, returning: false }
    toy.visible = true
    go(male, 'catch', dest)
    toast('Follow the yellow ball')
  } else if (kind === 'bug') {
    if (month === 3) return toast('Bugs return in spring')
    hoverBug(male)
  } else if (kind === 'bath') {
    let water = month !== 3 && male.state !== 'water'
    go(male, water ? 'water' : 'dust', water ? bathPos.clone() : dustPos.clone())
  } else if (kind === 'nest') home(male, 1)
  else if (kind === 'fly') {
    male.step = 1
    choose(male)
  }
}
function ballStep() {
  if (!ball) return
  let { from, dest, span, start, returning } = ball,
    t = clamp((age - start) / span)
  toy.position.copy(from).lerp(dest, t)
  toy.position.y += 4.905 * span * span * t * (1 - t)
  toy.rotation.x = age * 8
  if (!returning && t >= 0.7 && toy.position.distanceTo(male.pos) < 0.28) {
    ball = { from: toy.position.clone(), dest: from, span: 1.81, start: age, returning: true }
    male.target = null
    male.state = mode === 4 ? 'manual' : 'perch'
    male.wait = 0.12
    male.vel.setScalar(0)
    toast('Coming back! Press X when the ball gets close')
  } else if (t >= 1) {
    ball = null
    toy.visible = false
    if (returning) {
      toast('The ball landed · Press X to throw again')
    } else {
      toast('Missed! Try another toss')
      if (male.target?.kind === 'catch') choose(male)
    }
  }
}
function physics(b, dt) {
  const { vel, pos } = b
  let manual = mode === 4 && b === male && !night
  let dx = Number(keys.has('KeyD')) - Number(keys.has('KeyA')),
    dz = Number(keys.has('KeyS')) - Number(keys.has('KeyW'))
  let lift = Number(keys.has('Space')) - Number(keys.has('ShiftLeft') || keys.has('ShiftRight'))
  let input = manual && (dx || dz || lift)
  if (night) {
    let bed = b.female ? 3 : 1
    if (b.at !== bed && b.target?.index !== bed) {
      b.hold = false
      home(b, bed)
    }
  } else if (input) {
    if (b.target?.kind === 'eating') mealLeft = false
    b.target = null
    b.state = 'manual'
    b.at = -1
  }
  b.sleep = mix(b.sleep, night && b.at >= 0 ? 1 : 0, 1 - Math.exp(-dt * 2.4))
  if (!b.target && b.state !== 'manual') {
    if (b.at >= 0) {
      pos.copy(spot(b.at))
      if (b.at === 3) pos.z -= 0.034
    }
    if (!night && !manual && (b.wait -= dt) <= 0) choose(b)
    else if (manual && ['water', 'dust', 'feeding', 'eating'].includes(b.state) && (b.wait -= dt) <= 0)
      b.state = 'perch'
    if (!b.target) {
      let yaw = b.state === 'feeding' ? PI + 0.13 : pos.x < 0 ? -0.21 : PI + 0.21
      b.root.rotation.y +=
        Math.atan2(sin(yaw - b.root.rotation.y), cos(yaw - b.root.rotation.y)) * min(1, dt * 6)
      return
    }
  }
  let want = V(),
    dest = b.target
  if (dest) {
    let { kind, p, index } = dest
    if (index >= 0) {
      p.copy(spot(index))
      if (index === 3) p.z -= 0.034
    }
    if (kind === 'circle') {
      b.arc += dt * 0.96
      p.set(5.3 * cos(b.arc), 3.43 + 0.72 * sin(2 * b.arc), 5.3 * sin(b.arc))
      if (age > b.until) return home(b, b.female ? 2 : 0)
    }
    if (kind === 'hunt') p.copy(b.bug.g.position)
    let diff = Vto(pos, p),
      distance = diff.length()
    if (
      distance < (kind === 'hunt' ? 0.132 : kind === 'catch' ? 0.048 : 0.042) &&
      kind !== 'circle' &&
      kind !== 'catch'
    ) {
      arrive(b)
      return
    }
    let speed = kind === 'catch' ? 8.1 : kind === 'hunt' ? 6.9 : 5.4
    if (distance > 1.25 && kind !== 'catch' && kind !== 'circle') diff.y += min(1.24, distance * 0.15)
    if (pos.z < 1.54 && p.z >= 1.4 && pos.y > 5.68 && distance > 1.45) diff.z += 4
    if (p.y > 6.3 && distance > 0.69 && kind !== 'catch') {
      diff.y += 0.36
      diff.z += min(0.85, distance * 0.53)
    }
    if (pos.x * p.x < 0 && abs(pos.z) < 1.72 && abs(p.z) < 2.1) diff.z += 4.4
    want
      .copy(diff)
      .normalize()
      .multiplyScalar(min(speed, distance * (kind === 'catch' ? 11 : 5.4)))
  } else {
    want
      .set(dx, 0, dz)
      .applyAxisAngle(V(0, 1, 0), theta)
      .normalize()
      .multiplyScalar(5.85)
    want.y = lift * 3.65 - (input ? 0.19 : 0.78)
    if (!input && pos.y <= 0.034) {
      b.state = 'perch'
      vel.setScalar(0)
      return
    }
  }
  let r = Math.hypot(pos.x, pos.z)
  if (r < 2.18 && pos.y < 8.35) {
    let away = V(pos.x, 0, pos.z).normalize()
    want.addScaledVector(away, max(0, (2.18 - r) * 5.1))
    if (want.dot(away) < 0 && r < 1.6) want.addScaledVector(V(away.z, 0, -away.x), 3.6)
  }
  // Bound lift, drag and steering in SI units before integrating velocity.
  let accel = want
    .clone()
    .sub(vel)
    .multiplyScalar(dest ? 9.3 : 4.05)
  accel.y += 9.81
  accel.clampLength(0, dest?.kind === 'catch' ? 49 : 33)
  accel.y -= 9.81
  vel.addScaledVector(accel, dt)
  pos.addScaledVector(vel, dt)
  pos.y = min(15.6, max(0.026, pos.y))
  r = Math.hypot(pos.x, pos.z)
  let bound = r > 11.6 ? 11.6 : r < 1.08 && pos.y < 8.7 ? 1.08 : r
  if (r !== bound && r > 0.001) {
    pos.x *= bound / r
    pos.z *= bound / r
  }
  if (vel.length() > 0.11) {
    let yaw = Math.atan2(-vel.z, vel.x),
      delta = Math.atan2(sin(yaw - b.root.rotation.y), cos(yaw - b.root.rotation.y))
    b.root.rotation.y += delta * min(1, dt * 12)
    b.bank = mix(b.bank, min(0.63, max(-0.63, delta)), min(1, dt * 6))
  }
  if (manual && !dest) {
    for (let bug of insects)
      if (bug.g.visible && pos.distanceTo(bug.g.position) < 0.23) {
        bug.back = age + 13
        b.hold = true
        toast('Caught a bug · Press B to feed the chicks')
      }
  }
}
function flockStep(dt) {
  growth.scale.setScalar(sizeFactor)
  bugs.visible = !night && month !== 3
  for (let { g, id: i, back } of insects) {
    let a = i * 2.4 + age * 0.28
    g.position.set(
      3.33 * cos(a) + 0.71 * sin(age * 1.56 + i),
      1.85 + sin(a * 3) * 0.54 + 0.32 * cos(age * 2.3 + i),
      3.52 + sin(a) * 1.41,
    )
    g.rotation.y = age * 1.9
    g.scale.y = 0.7 + 0.39 * cos(age * 54)
    g.visible = bugs.visible && age > back
  }
  if (night && ball) {
    ball = null
    toy.visible = false
  }
  for (let b of flock) {
    for (let r = dt; r > 0; r -= 1 / 90) physics(b, min(1 / 90, r))
    b.pose(age, dt)
  }
  birdSpot.value.copy(male.pos)
  ballStep()
  seedsOnPath.visible = mealLeft
  chicks.forEach(({ g, face, jaw }, i) => {
    g.position.copy(spot(3)).add(V((i - 0.5) * 0.054, 0.011, 0.027))
    let ask = night
      ? 0
      : age < feedUntil
        ? 1
        : clamp((0.8 - progress.chicks[i]) * 1.4) * max(0, sin(age * 3.5 + i * 3))
    face.position.y = 0.022 + 0.013 * ask + 0.0019 * sin(age * 5 + i) - (night ? 0.017 : 0)
    face.rotation.set(-ask * 0.68 + (night ? 0.75 : 0), 0.32 * cos(age + i), 0.13 * sin(age * 3 + i))
    jaw.rotation.x = 0.84 * ask
  })
  spray.forEach((g, i) => {
    let b = flock.find((x) => x.state === (i % 2 ? 'water' : 'dust'))
    g.visible = !!b
    if (!b) return
    let u = (age * 1.66 + i * 0.397) % 1
    g.position
      .copy(b.pos)
      .add(V(cos(i * 17) * u * 0.28, u * (1 - u) * (0.44 + 0.61 * abs(sin(i))), sin(i * 17) * u * 0.28))
    g.scale.setScalar(i % 2 ? 1 : 1.7 * u)
  })
}
