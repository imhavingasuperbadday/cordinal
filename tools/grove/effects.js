// A fixed-step trajectory table lets paused and exported scenes share identical physics.
const litter = group(scene),
  petals = group(scene),
  frost = group(scene)
const russet = [0xd03916, 0xf46210, 0xffb423, 0xf4860e, 0xc6350b, 0xf6c627]
scatter(
  1740,
  (x, z, r) => {
    let a = rnd(-PI, PI),
      s = rnd(0.067, 0.215)
    if (r < 4.12 || r > 5.35 || rand() < 0.14) leaf(x, 0.011, z, s, a, pick(russet), 0.014)
  },
  1.05,
  7.87,
)
bake(litter)
scatter(
  800,
  (x, z) => leaf(x, 0.014, z, rnd(0.04, 0.113), rnd(0, tau), pick([0xffc9cd, 0xffedf2, 0xff9ea9]), 0.02),
  1.05,
  7.73,
)
bake(petals)
for (let sign of [-1, 1]) {
  for (let i = 0; i < 31; i++) {
    let a = rnd(2.46, 3.49),
      x = sign * a * 1.55,
      z = (sign > 0 ? 1.29 + (a - 2.35) * 0.072 : 1.12) * 1.37 + 0.08
    let y = sign > 0 ? 4.196 + (a - 2.35) * 0.116 : 4.49 + (a - 2.46) * 0.19
    twig(
      [x, y, z],
      [x + 0.006, y - rnd(0.29, 0.72), z],
      rnd(0.022, 0.071),
      pick([0xd1effa, 0xe4fbfe, 0xb1dbef]),
      0.002,
      5,
    )
  }
}
bake(frost)
const leaves = []
for (let i = 0; i < 163; i++) {
  let g = group(scene),
    color = pick(russet),
    s = rnd(0.123, 0.236)
  leaf(-s * 0.5, 0, 0, s, 0, color, -0.01)
  twig([-s * 0.67, 0.001, 0], [s * 0.23, 0.012, 0], 0.003, 0x8d4328, 0.001, 3)
  const mesh = bake(g)
  let x = rnd(-6.95, 6.95),
    z = rnd(-2.79, 3.14),
    y = rnd(8.8, 12.15) - abs(x) * 0.31
  let vx = rnd(-0.3, 0.3),
    vy = 0,
    vz = rnd(-0.35, 0.35),
    seed = rnd(0, 40),
    roll = rnd(0, tau),
    pitch = 1,
    spin = rnd(-3, 3),
    drag = rnd(2.67, 5.9),
    rest = 0
  let track = [],
    dt = 1 / 40
  for (let j = 0; j < 40 * 16; j++) {
    let t = j * dt,
      flutter = sin(t * 5.4 + seed),
      gust = sin(0.6 * t + z * 0.66) + 0.36 * sin(2.3 * t + x * 0.31)
    let floor = x * x + z * z < 64 ? 0.013 : -0.213
    if (y <= floor && abs(vy) < 0.37) {
      y = floor
      vy = 0
      rest += dt
      vx *= 0.83
      vz *= 0.83
      roll *= 0.73
      pitch *= 0.64
    } else {
      vx += dt * ((0.34 + gust * 0.79 - vx) * 2.8 + flutter * 4)
      vz += dt * ((sin(x + t) - vz) * 1.65 + 2 * cos(seed + 3 * t))
      vy += dt * (-9.81 - vy * abs(vy) * drag * (0.45 + 0.55 * flutter * flutter))
      roll += dt * (spin + cos(t * 4 + seed) * 4)
      pitch = 0.29 + 0.88 * flutter
      y += vy * dt
      if (y < floor) {
        y = floor
        vy = -vy * 0.159
        vx *= 0.56
        vz *= 0.56
        roll %= tau
      }
    }
    x += vx * dt
    z += vz * dt
    track.push([x, y, z, roll, seed + spin * (t - rest), pitch])
    if (rest > 0.41) break
  }
  leaves.push({ g, mesh, track, start: rnd(0, 16), original: mesh.geometry.attributes.tint.array.slice() })
}
function precipitation(snow) {
  let geo = new T.BufferGeometry(),
    pos = [],
    sizes = [],
    uvs = [],
    ind = []
  let count = snow ? 5650 : 4350
  for (let i = 0; i < count; i++) {
    let x = rnd(-19, 19),
      y = rnd(0, 19),
      z = rnd(-17, 20),
      v = rand(),
      k = i * 4
    for (let n = 0; n < 4; n++) {
      pos.push(x, y, z)
      sizes.push(v)
      uvs.push((n % 2) - 0.5, Math.floor(n / 2) - 0.5)
    }
    ind.push(k, k + 1, k + 2, k + 2, k + 1, k + 3)
  }
  geo.setIndex(ind)
  for (let [n, arr, len] of [
    ['position', pos, 3],
    ['size', sizes, 1],
    ['corner', uvs, 2],
  ])
    geo.setAttribute(n, new T.Float32BufferAttribute(arr, len))
  let obj = new T.Mesh(
    geo,
    new T.ShaderMaterial({
      uniforms: { t: clock, strength: { value: 1 } },
      transparent: true,
      depthWrite: false,
      side: T.DoubleSide,
      vertexShader: `uniform float strength;attribute float size;attribute vec2 corner;uniform float t;varying float opacity;
 void main(){
 vec3 p=position;
 float a=p.y+size*7.;
 p.y=mod(p.y-t*(${snow ? '1.05+size*.91' : '9.5+size*4.'}),19.)-.15;
 p.x+=${snow ? 'sin(p.y*1.81+a)*.345+cos(t*1.15+a)*.48' : '-p.y*.17'};
 p.z+=.18*sin(a+p.y*.88);
 vec4 v=modelViewMatrix*vec4(p,1.);
 float d=-v.z;
 opacity=strength*smoothstep(.65,2.4,d)*(1.-smoothstep(28.,53.,d))*(.42+size*.56);
 ${snow ? 'v.xy+=corner*max(.026+size*.059,d*.00255);' : 'v.xy+=vec2(corner.x*max(.009,d*.0019)-corner.y*.061,corner.y*(.22+.14*size));'}
 gl_Position=projectionMatrix*v;
 }`,
      fragmentShader: `varying float opacity;void main(){gl_FragColor=vec4(${snow ? '1.,1.,1.,opacity' : '.78,.919,1.,opacity*.61'});}`,
    }),
  )
  obj.frustumCulled = false
  scene.add(obj)
  return obj
}
let flakes = precipitation(true),
  drops = precipitation(false),
  lastSeason = -1
function climate(s, t, ice, wet) {
  const bare = s === 3 && report && !report.groundSnow
  seasonID.value = report?.groundSnow ? 3 : bare ? 3.5 : s
  rainAmt.value = snowing() ? 0 : wet
  frozen.value = report || s === 3 ? ice : 0
  skyCover.value = report ? max(report.cover / 100, wet * .78) : wet
  mist.value = report?.fog ? .72 : 0
  clouds.visible = !report || report.cover > 12
  breeze.value = (s == 2 ? 1.42 : 1) + 0.38 * sin(t * 1.09) + rainAmt.value * 0.57
  if (report) breeze.value *= .25 + min(2.5, report.speed / 16)
  let winter = s == 3
  drops.material.uniforms.strength.value = flakes.material.uniforms.strength.value = wet
  flakes.visible = !!wet && snowing()
  drops.visible = !!rainAmt.value
  foliage.visible = summerTwigs.visible = tufts.visible = !winter
  frost.scale.setScalar(sizeFactor)
  frost.visible = report ? report.temp <= -1 : winter
  blooms.visible = s <= 1
  fungi.visible = s === 1 || s === 2
  litter.visible = s === 2
  petals.visible = s === 0
  sprigs.forEach((o) => (o.visible = !winter))
  for (let [i, { g, mesh, track, start, original }] of leaves.entries()) {
    g.visible = !winter && i < [74, 22, 163, 0][s]
    if (!g.visible) continue
    if (s !== lastSeason) {
      let colors = mesh.geometry.attributes.tint
      for (let j = 0; j < colors.count; j++) {
        let k = original[j * 3]
        if (s === 0) colors.setXYZ(j, 1, 0.55 + 0.34 * k, 0.7 + 0.23 * k)
        else if (s === 1) colors.setXYZ(j, 0.42 * k, 0.59 + 0.31 * k, 0.09)
        else colors.setXYZ(j, k, original[j * 3 + 1], original[j * 3 + 2])
      }
      colors.needsUpdate = true
    }
    let t0 = (((t + start) % 16) + 16) % 16,
      u = min(t0 * 40, track.length - 1),
      j = Math.floor(u),
      p = track[j],
      q = track[min(j + 1, track.length - 1)]
    let at = (k) => mix(p[k], q[k], u - j)
    g.position.set(at(0), at(1), at(2))
    g.rotation.set(at(3), at(4), at(5), 'YXZ')
    g.scale.setScalar((s == 0 ? 0.61 : 1) * min(1, t0 * 3, (16 - t0) * 2))
  }
  lastSeason = s
}
