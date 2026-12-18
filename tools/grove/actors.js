function adult(female) {
  // Local axes: the bird faces +X, Y is up
  const root = group(scene),
    body = group(root),
    head = group(body, 0.233, 0.239, 0),
    tail = group(body, -0.274, -0.052, 0)
  let red = 0xf62926,
    dark = 0x9f1627,
    black = 0x221928
  blob(0, 0, 0, 0.478, 0.322, 0.295, 0xe52123, 2, 0.45, 0.26)
  blob(0.102, -0.017, 0, 0.338, 0.299, 0.275, 0xfa3220, 1, 0.36, 0.21)
  blob(-0.225, 0.039, 0, 0.296, 0.236, 0.227, 0xd51424, 1, 0.51)
  bake(body)
  blob(0, 0.009, 0, 0.277, 0.277, 0.253, red, 2, 0.1, 0.17)
  // sharply swept crest
  limb(
    [
      [0.022, 0.145, 0, 0.201],
      [-0.055, 0.302, 0, 0.129],
      [-0.195, 0.463, 0, 0.014],
    ],
    0xf32a1f,
    8,
  )
  limb(
    [
      [-0.096, 0.126, 0, 0.166],
      [-0.163, 0.25, 0, 0.1],
      [-0.29, 0.352, 0, 0.007],
    ],
    0xc31222,
    7,
  )
  blob(0.174, -0.05, 0, 0.123, 0.199, 0.196, black, 1, 0.046, 0.16)
  blob(0.151, -0.184, 0, 0.105, 0.133, 0.123, 0x271725, 1, 0.19)
  let eyes = []
  for (let i of [-1, 1]) {
    blob(0.128, -0.007, i * 0.159, 0.126, 0.132, 0.086, 0x261925, 1, -0.1, 0.16)
    blob(0.112, 0.04, i * 0.212, 0.071, 0.069, 0.038, 0x47282c, 1)
  }
  bake(head)
  for (let i of [-1, 1]) {
    let eye = group(head, 0.111, 0.041, i * 0.232)
    eyes.push(eye)
    blob(0.002, 0.002, 0, 0.057, 0.057, 0.029, 0x100f19, 1)
    blob(0.018, 0.023, i * 0.024, 0.016, 0.017, 0.008, 0xfffccc, 0, 0, 0)
    bake(eye)
  }
  const bill = group(head, 0.239, -0.064, 0)
  function beak(upper) {
    let s = upper ? 1 : -1,
      h = upper ? 0.109 : 0.078,
      x = upper ? 0.217 : 0.194
    let a = [0, 0, -0.117],
      b = [0, 0, 0.117],
      c = [x, 0, 0],
      d = [0.054, h * s, 0]
    for (let i of [-1, 1]) {
      let l = [0.083, s * h * 0.52, i * 0.079],
        q = i > 0 ? b : a
      tri(q, l, c, upper ? 0xff8220 : 0xf96211)
      tri(q, l, d, upper ? 0xffaa17 : 0xff6b10)
      tri(d, c, l, upper ? 0xffbc34 : 0xff7d1f)
    }
    tri(a, b, c, 0x691e21)
    tri(a, b, d, 0xf3760d)
  }
  beak(false)
  bake(bill)
  const upper = group(head, 0.239, -0.056, 0)
  beak(true)
  bake(upper)
  for (let i = -2; i <= 2; i++) {
    let z = i * 0.041
    limb(
      [
        [0, 0, z, 0.051],
        [-0.45, 0.008, z * 1.18, 0.046],
        [-1.014 + abs(i) * 0.044, -0.021, z * 1.5, 0.034],
      ],
      i % 2 ? 0xa41226 : 0xca1b29,
      5,
    )
  }
  bake(tail)
  const folds = [],
    wings = [],
    feet = []
  for (let side of [-1, 1]) {
    let fold = group(body, 0.04, 0.087, side * 0.218)
    folds.push(fold)
    for (let i = 0; i < 6; i++) {
      let u = i / 5
      blob(
        -0.366 + u * 0.096,
        -0.095 - u * 0.106,
        side * (0.02 + u * 0.015),
        0.343 - u * 0.091,
        0.052,
        0.046,
        i % 2 ? 0x951329 : 0xb51a2a,
        0,
        0.425 + 0.33 * u,
        0.22,
      )
    }
    blob(-0.12, -0.056, side * 0.059, 0.284, 0.157, 0.069, 0xd41929, 1, 0.438)
    for (let j = 0; j < 4; j++)
      blob(
        -0.202 + j * 0.062,
        -0.04 - j * 0.032,
        side * 0.112,
        0.093,
        0.041,
        0.019,
        j % 2 ? 0xf83522 : 0xef261c,
        0,
        0.64,
      )
    bake(fold)
    let wing = group(body, 0.053, 0.102, side * 0.169),
      tip = group(wing, 0.046, 0.016, side * 0.485)
    wings.push({ wing, tip, side })
    blob(-0.069, 0, side * 0.262, 0.273, 0.079, 0.336, 0xe82525, 1, 0, 0.21, -side * 0.28)
    for (let j = 0; j < 6; j++)
      blob(
        -0.26,
        -0.02,
        side * (0.07 + j * 0.081),
        0.259,
        0.034,
        0.076,
        j % 2 ? 0xc31928 : 0xaf1429,
        0,
        0.095,
        0.25,
        -side * 0.29,
      )
    bake(wing)
    for (let j = 0; j < 8; j++) {
      let f = j / 7,
        len = 0.76 - 0.35 * f * f,
        angle = 0.19 + 1.08 * f
      blob(
        -0.054 - 0.53 * len * sin(angle) - 0.252 * f,
        -0.02 * f,
        side * (len * 0.46 * cos(angle)),
        len * 0.56,
        0.032,
        0.082,
        j % 2 ? 0xb71628 : 0x941730,
        0,
        -0.02,
        0.28,
        side * (PI / 2 + angle),
      )
    }
    blob(-0.124, 0.008, side * 0.082, 0.227, 0.065, 0.306, 0xe12225, 1, 0, 0.2, side * 0.56)
    bake(tip)
    let foot = group(root, 0, 0, side * 0.101)
    feet.push(foot)
    limb(
      [
        [-0.036, 0.24, 0, 0.025],
        [-0.067, 0.127, 0, 0.02],
        [0.016, 0.006, 0, 0.017],
      ],
      0x8c4839,
      5,
    )
    for (let i of [-1, 0, 1])
      limb(
        [
          [0.01, 0.01, 0, 0.014],
          [0.091, 0.004, i * 0.047, 0.012],
          [0.124, -0.049, i * 0.059, 0.006],
        ],
        0x66312a,
        4,
      )
    twig([0, 0, 0], [-0.08, -0.033, 0], 0.013, 0x643532, 0.006)
    bake(foot)
  }
  const birdScale = 0.111
  root.scale.setScalar(birdScale)

  if (female)
    root.traverse((o) => {
      if (!o.isMesh) return
      const c = o.geometry.attributes.tint
      for (let j = 0; j < c.count; j++) {
        let r = c.getX(j),
          g = c.getY(j),
          b = c.getZ(j)
        if (r > g * 1.7 && r > 0.38 && g < 0.34) c.setXYZ(j, r * 0.84, r * 0.52 + g * 0.3, r * 0.37)
      }
    })
  const food = group(head, 0.42, -0.07, 0.012)
  blob(0, 0, 0, 0.064, 0.055, 0.064, 0xffcd52, 1)
  bake(food)
  food.visible = false
  const actor = {
    root,
    body,
    head,
    tail,
    bill,
    upper,
    eyes,
    folds,
    wings,
    feet,
    food,
    female,
    pos: root.position,
    vel: V(),
    state: 'perch',
    target: null,
    at: female ? 2 : 0,
    wait: female ? 8 : 5,
    air: 0,
    bank: 0,
    hold: false,
    sleep: 0,
    step: 0,
  }
  actor.pose = (t, dt) => {
    let { state, vel, at, sleep, bank } = actor
    let air = (actor.air = mix(
      actor.air,
      actor.target || state === 'manual' ? 1 : 0,
      1 - Math.exp(-dt * 21),
    ))
    let seat = at === 1 || at === 3 || state === 'water' || state === 'dust' ? 1 - air : 0
    let bath = state === 'water' || state === 'dust'
    let eat = state === 'feeding' || state === 'eating'
    let phase = tau * (t * 8.8 + 0.17 * sin(t * 7.5)),
      flap = cos(phase)
    if (bath) flap = sin(t * 32)
    let land = 0,
      dip = eat ? 0.12 * (0.5 + 0.5 * sin(t * 10)) : 0
    let s = cos(root.rotation.y) > 0 ? 1 : -1,
      D = vel.clone().normalize()
    let sing = !female && canSing() ? song[Math.floor(time * 50) % song.length] : 0,
      breath = 0.012 * sin(t * 6.5),
      lean = sin(t * 3.2) * 0.026
    let u = t % 5
    food.visible = actor.hold
    body.position.y =
      0.475 +
      breath -
      0.29 * seat -
      dip -
      0.24 * air +
      0.027 * sing +
      air * 0.061 * flap -
      (bath ? 0.13 + 0.055 * flap : 0)
    body.rotation.z = lean - 0.45 * air + 0.095 * sing + 0.13 * land + air * 0.4 * D.y
    body.rotation.x = bank * air + (bath ? 0.36 * flap : 0)
    let turn =
      (ease((u - 0.24) * 6) - ease((u - 1.61) * 6)) * 0.42 +
      (ease((u - 3.57) * 7) - ease((u - 4.76) * 8)) * 0.81
    head.rotation.y = -(turn + 0.11 * sin(t * 3.1)) * s * (1 - air)
    head.rotation.z =
      0.09 +
      0.2 * sing +
      0.08 * sin(4 * t) +
      air * 0.33 -
      0.39 * (ease((u - 4.1) * 7) - ease((u - 4.54) * 6))
    head.rotation.x = 0.112 * sin(t * 4.1)
    bill.rotation.z = -0.39 * sing
    upper.rotation.z = 0.13 * sing
    head.rotation.y += sleep * 1.82
    head.rotation.z -= sleep * 0.55 + (eat ? 0.59 * (0.5 + 0.5 * sin(t * 10)) : 0)
    head.position.y = 0.239 - 0.11 * sleep
    body.rotation.z -= 0.18 * sleep
    for (let eye of eyes)
      eye.scale.y = (1 - 0.992 * sleep) * (1 - 0.956 * max(0, 1 - abs(((t + 0.28) % 2.23) - 1.1) * 14))
    tail.rotation.z = 0.276 + 0.07 * sin(4 * t) + 0.11 * sin(9 * t) - 0.38 * seat - 0.24 * air
    tail.rotation.y = 0.081 * sin(3 * t) + 0.1 * air * bank
    for (let fold of folds) {
      fold.visible = air < 0.95
      fold.scale.setScalar(1 - 0.65 * ease(air))
      fold.rotation.z = 0.03 * sin(t * 5) + 0.075 * land + (bath ? 0.48 * flap : 0)
    }
    for (let { wing, tip, side } of wings) {
      wing.visible = air > 0.05
      wing.scale.set(1, 0.55 + 0.45 * air, 0.12 + 0.88 * ease(air))
      wing.rotation.x = -side * (0.24 + 1.02 * flap)
      wing.rotation.y = side * (0.18 - 0.21 * flap + 0.91 * (1 - air))
      tip.rotation.x = -side * (0.49 * sin(phase) - 0.2)
      tip.rotation.y = side * (0.065 - 0.23 * sin(phase))
    }
    for (let ft of feet) {
      ft.visible = air < 0.7 && seat < 0.57
      ft.scale.y = 1 - dip * 2.1
      ft.position.y = air * 0.091
    }
  }

  return actor
}
const male = adult(false),
  mate = adult(true),
  root = male.root
