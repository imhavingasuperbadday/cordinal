const water = new T.Mesh(
  new T.PlaneGeometry(175, 175),
  new T.ShaderMaterial({
    uniforms: { t: clock },
    vertexShader: `varying vec3 w;void main(){w=(modelMatrix*vec4(position,1.)).xyz;gl_Position=projectionMatrix*viewMatrix*vec4(w,1.);}`,
    fragmentShader: `
varying vec3 w;uniform float t;
float hash(vec2 p){return fract(sin(dot(p,vec2(73.3,12.7)))*1345.63);}
void main(){float d=length(w.xz);vec2 p=w.xz;
float q=floor(p.y*8.); float n=hash(vec2(floor(p.x*1.7+sin(t+q)*.75+q*.37),q));
vec3 c=mix(vec3(.26,.715,.75),vec3(.69,.89,.84),smoothstep(8.,32.,d));
if(n>.83)c+=.058;
if(n>.974 && sin(t*2.+q)>-.15)c=vec3(1.,1.,.89);
if(d<8.19+.089*sin(t*2.+p.x*2.)+n*.14)c=mix(c,vec3(.915,1.,.859),.45);
gl_FragColor=vec4(c,1.);}`,
  }),
)
water.rotation.x = -PI / 2
water.position.y = -0.23
scene.add(water)
for (let j = 0; j < 2; j++)
  for (let i = 0; i < 95; i++) {
    let a = (tau * (i + rand())) / 95,
      r = rnd(29, 35) + j * 14,
      x = r * cos(a),
      z = r * sin(a),
      h = rnd(3, 9) + j * 3
    twig([x, 0, z], [x, h * 0.47, z], h * 0.044, 0x614937, h * 0.029)
    blob(x, -0.5, z, 4, 1.33, 4, j ? 0x41777a : 0x598566, 0)
    for (let k = 0; k < 3; k++) {
      let b = 0.15 + k * 0.221
      limb(
        [
          [x, h * b, z, h * (0.24 - 0.047 * k)],
          [x, h * (b + 0.46), z, 0.02],
        ],
        j ? 0x2f6872 : pick([0x397363, 0x366960, 0x578752]),
        6,
        0.03,
      )
    }
  }
const forest = bake()
const clouds = new T.Group()
scene.add(clouds)
for (let i = 0; i < 19; i++) {
  let a = (i * tau) / 19,
    y = rnd(7.6, 16.8)
  for (let j = -4; j <= 4; j++) {
    let u = a + j * 0.037,
      h = rnd(1, 3) * (5 - abs(j)) * 0.37
    for (let k = 0; k < 2; k++) {
      let p = (s, b) => [49 * cos(u + s), y + b, 49 * sin(u + s)]
      quad(
        p(-0.023, k ? 0 : -0.71),
        p(0.023, k ? 0 : -0.71),
        p(0.023, k ? h : 0),
        p(-0.023, k ? h : 0),
        k ? 0xfff9db : 0xffdfbf,
      )
    }
  }
}
let cloudMesh = bake(clouds)
cloudMesh.material = mat.clone()
cloudMesh.material.fragmentShader = mat.fragmentShader.replace('fog*.94', 'fog*.2')
// circular lawn, path and dappled canopy shade
let tex = document.createElement('canvas')
tex.width = tex.height = 512
let ctx = tex.getContext('2d')
ctx.fillStyle = '#aed75b'
ctx.fillRect(0, 0, 512, 512)
function patches(n, colors, size, lo, hi) {
  scatter(
    n,
    (x, z) => {
      ctx.fillStyle = pick(colors)
      ctx.fillRect(256 + x, 256 + z, rnd(1, size), rnd(1, size * 0.58))
    },
    lo,
    hi,
  )
}
patches(5400, ['#a5ce55', '#a0cd55', '#bbdc60', '#98c452'], 18, 0, 256)
ctx.strokeStyle = '#e9c27b'
ctx.lineWidth = 33
ctx.beginPath()
ctx.arc(256, 256, 151, 0, tau)
ctx.stroke()
patches(1050, ['#e9c27b', '#e3bb71', '#f1cf83'], 7, 133, 165)
patches(760, ['#a1c654', '#bbd45a', '#eac679', '#d7bb67'], 6, 164, 170)
patches(630, ['#a1c654', '#bbd45a', '#d7bb67'], 5, 129, 135)
patches(1700, ['#759f46', '#8eb84c', '#94b94d'], 14, 211, 256)
function shadow(x, z, w, d, col) {
  ctx.fillStyle = col
  ctx.beginPath()
  ctx.ellipse(256 + x * 32, 256 + z * 32, w * 32, d * 32, 0, 0, tau)
  ctx.fill()
}
shadow(1.25, -0.58, 4.2, 2.85, '#24495436')
scatter(
  80,
  (x, z, r) => shadow(1.5 + x, -0.58 + z * 0.67, rnd(0.55, 1.45), rnd(0.45, 1), '#2243570a'),
  0,
  4.4,
)
shadow(0.26, -0.11, 1.45, 1, '#26374b48')
shadow(0.12, 0, 1.05, 0.72, '#37343d80')
let lawnTex = new T.CanvasTexture(tex)
lawnTex.magFilter = lawnTex.minFilter = T.NearestFilter
lawnTex.generateMipmaps = false
lawnTex.colorSpace = T.NoColorSpace
let grass = new T.Mesh(new T.CircleGeometry(8, 96), new T.MeshBasicMaterial({ map: lawnTex }))
grass.rotation.x = -PI / 2
scene.add(grass)
limb(
  [
    [0, -0.34, 0, 7.93],
    [0, -0.05, 0, 8],
    [0, -0.008, 0, 8],
  ],
  0x876145,
  80,
  0.1,
)
function leaf(x, y, z, s, a, c, rise = 0.36) {
  let dx = cos(a) * s,
    dz = sin(a) * s,
    dy = rise * s
  let p = (l, w, h) => [x + l * dx + w * dz, y + dy * l + s * h, z + l * dz - w * dx]
  let tip = p(1, 0, 0),
    base = p(0, 0, 0),
    m = p(0.48, 0, 0.12)
  for (let k of [-1, 1]) {
    let edge = p(0.47, k * 0.31, 0.06)
    quad(base, edge, tip, m, c, k == 1 ? 1 : 0.88)
  }
}
function shrub(x, z, s) {
  shadow(x, z, 1.25 * s, 0.86 * s, '#2742396e')
  let pal = pick([
    [0x356d49, 0x488e48, 0x81bc47, 0xb1d44d],
    [0x296449, 0x388454, 0x65ae58, 0x94ca51],
    [0x356449, 0x4a8942, 0x77b33a, 0xaac743],
  ])
  for (let i = 0; i < 6; i++) {
    let a = i * 2.4,
      r = i == 0 ? 0 : 0.54 * s,
      h = i == 0 ? 0.68 * s : rnd(0.25, 0.48) * s
    let X = x + cos(a) * r,
      Z = z + sin(a) * r
    blob(X, h * 0.61, Z, 0.6 * s, h, 0.59 * s, pal[i == 0 ? 2 : 1], 0)
    wind = 0.038
    for (let j = 0; j < 26; j++) {
      let b = j * 2.4,
        v = rand(),
        u = sqrt(1 - v * v)
      leaf(
        X + cos(b) * u * s * 0.49,
        h * (0.6 + 0.88 * v),
        Z + sin(b) * u * s * 0.49,
        rnd(0.2, 0.42) * s,
        b,
        pal[v > 0.62 ? pick([2, 3]) : pick([0, 1, 2])],
        v * 0.9 + rnd(-0.4, 0.5),
      )
    }
    wind = 0
  }
}
for (let i = 0; i < 39; i++) {
  let a = ((i + rand() * 0.4) * tau) / 39
  if (sin(a) > 0.9 || i % 10 == 1) continue
  let r = rnd(6.87, 7.46)
  shrub(r * cos(a), r * sin(a), rnd(0.62, 1.23) * (sin(a) > 0.54 ? 0.66 : 1))
}
scatter(
  75,
  (x, z, r) => {
    let s = rnd(0.12, 0.51)
    blob(x, s * 0.24, z, s, 0.76 * s, s * 0.82, pick([0x939283, 0xb6ac8f, 0x8a9680]), 0, rnd(-0.3, 0.3))
    shadow(x, z, s * 1.15, s * 0.86, '#34493470')
  },
  5.52,
  7.95,
)
const shrubs = bake()
wind = 0.025
scatter(
  1330,
  (x, z, r) => {
    if ((r > 4.06 && r < 5.41) || r < 1) return
    let h = rnd(0.065, 0.24),
      c = pick([0x579141, 0x7aac38, 0xd0e95a, 0x8fc13f, 0x6dab46])
    for (let i = -1; i <= 1; i++)
      tri(
        [x + i * h * 0.17, 0.002, z],
        [x + i * h * 0.64, h * rnd(0.55, 1.32), z + 0.05],
        [x + h * (0.3 + i * 0.17), 0.002, z + 0.024],
        c,
      )
  },
  1,
  7.97,
)
const tufts = bake()
wind = 0.025
function flower(x, z, h, c) {
  let w = h * 0.22
  twig([x, 0, z], [x, h, z], 0.013, 0x488040, 0.012, 3)
  leaf(x, h * 0.4, z, h * 0.56, x * 33, 0x54953e)
  for (let i = 0; i < 5; i++) {
    let a = (i * tau) / 5
    blob(
      x + cos(a) * w,
      h + sin(a) * w * 0.68,
      z - sin(a) * w * 0.74,
      0.74 * w,
      w * 0.65,
      0.68 * w,
      c,
      0,
      a,
      0.1,
    )
  }
  blob(x, h + w * 0.29, z + w * 0.35, w * 0.57, w * 0.57, w * 0.56, 0xffa029)
}
scatter(
  63,
  (x, z, r) => {
    if (r > 3.7 && r < 5.68) return
    let c = pick([0xfff6cc, 0xfffbee, 0xffc535, 0xff8c60, 0xffde48])
    scatter(5, (a, b) => flower(x + a, z + b, rnd(0.18, 0.43), c), 0, 0.46)
  },
  1.6,
  7,
)
const blooms = bake()
wind = 0
for (let [x, z, s] of [
  [-1.34, 0.66, 0.39],
  [-1.69, 0.84, 0.24],
  [1.42, 0.27, 0.23],
  [2.72, 2.21, 0.35],
  [2.41, 2.41, 0.21],
  [-4.34, -1.9, 0.3],
]) {
  twig([x, 0, z], [x, s, z], s * 0.24, 0xffedc2, s * 0.18, 7)
  blob(x, s, z, s * 0.71, s * 0.5, s * 0.71, 0xe24d23, 1)
  for (let i = 0; i < 5; i++)
    blob(
      x + cos(i * 2.4) * s * 0.42,
      s * 1.32,
      z + sin(i * 2.4) * s * 0.42,
      s * 0.12,
      s * 0.092,
      s * 0.12,
      0xffe9ae,
    )
}
const fungi = bake()
