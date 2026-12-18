const $ = (id) => document.getElementById(id),
  canvas = $('view')
const R = new T.WebGLRenderer({ canvas, antialias: false, alpha: false, preserveDrawingBuffer: true }),
  scene = new T.Scene(),
  cam = new T.PerspectiveCamera(42, 1, 0.02, 140)
const { cos, sin, PI, abs, min, max, pow, sqrt } = Math,
  tau = PI * 2
let seed = 981
function rand() {
  return (seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0) / 4294967296
}
const rnd = (a, b) => a + (b - a) * rand(),
  pick = (a) => a[Math.floor(rand() * a.length)],
  clamp = (x) => min(1, max(0, x)),
  ease = (t) => ((t = clamp(t)), t * t * (3 - 2 * t)),
  mix = (a, b, t) => a + (b - a) * t
const V = (x = 0, y = 0, z = 0) => new T.Vector3(x, y, z),
  vec = (a) => V(...a)
const clock = { value: 0 }
const target = new T.WebGLRenderTarget(1, 1, {
  magFilter: T.NearestFilter,
  minFilter: T.NearestFilter,
  depthTexture: new T.DepthTexture(1, 1),
})
const post = new T.Scene(),
  quadCam = new T.OrthographicCamera(-1, 1, 1, -1, 0, 1),
  res = { value: new T.Vector2() }
post.add(
  new T.Mesh(
    new T.PlaneGeometry(2, 2),
    new T.ShaderMaterial({
      uniforms: { pic: { value: target.texture }, depth: { value: target.depthTexture }, res },
      vertexShader: 'varying vec2 v; void main(){v=uv;gl_Position=vec4(position.xy,0.,1.);}',
      fragmentShader: `
varying vec2 v; uniform sampler2D pic,depth; uniform vec2 res;
float z(vec2 uv){return 0.02/(1.-texture2D(depth,uv).r*(1.-.02/140.));}
void main(){
 vec3 c=texture2D(pic,v).rgb;vec2 p=1./res; float d=z(v);
 float dz=max(max(z(v+vec2(p.x,0.)),z(v-vec2(p.x,0.))),max(z(v+vec2(0.,p.y)),z(v-vec2(0.,p.y))))-d;
 float edge=smoothstep(.018,.05,dz/d)*(1.-smoothstep(22.,42.,d));
 c=mix(c,c*.29+vec3(.062,.05,.077),edge*.87);
 c*=1.04-.23*dot(v-.5,v-.5);
 gl_FragColor=vec4(floor(c*43.+.5)/43.,1.);
}`,
    }),
  ),
)
const birdSpot = { value: V(20, 20, 20) }
const mat = new T.ShaderMaterial({
  side: T.DoubleSide,
  uniforms: { t: clock, birdSpot },
  vertexShader: `
 attribute vec3 tint;attribute float sway; varying vec3 c; varying vec3 world; uniform float t;
 void main(){
 vec3 p=position;
 p.x+=sway*(.66*sin(t*1.64+p.z*.78+p.x*.62)+.34*cos(t*3.1+p.y*2.));
 p.y+=sway*.36*sin(t*2.1+p.x+p.z);
 gl_Position=projectionMatrix*modelViewMatrix*vec4(p,1.);
 world=(modelMatrix*vec4(p,1.)).xyz;c=tint;}`,
  fragmentShader: `
 varying vec3 c;varying vec3 world;uniform vec3 birdSpot;
 void main(){float fog=smoothstep(10.,61.,length(world.xz));
 vec3 col=c;
 if(c.r>c.g*1.32&&c.b<c.g&&c.g>.17&&c.r<.84){
 vec3 q=(world-birdSpot)*9.;
 float shadow=(1.-smoothstep(.12,.4,length(q.xz*vec2(.8,1.45))))*(1.-smoothstep(.15,.86,abs(q.y)))*step(q.y,.055);
 col*=1.-.33*shadow;
 }
 gl_FragColor=vec4(mix(col,vec3(.78,.915,.86),fog*.94),1.);}`,
})
const sky = new T.Mesh(
  new T.SphereGeometry(107, 32, 20),
  new T.ShaderMaterial({
    side: T.BackSide,
    vertexShader: `varying vec3 dir;void main(){dir=position;gl_Position=projectionMatrix*modelViewMatrix*vec4(position,1.);}`,
    fragmentShader: `varying vec3 dir;void main(){vec3 d=normalize(dir);float h=clamp(d.y*2.2+.12,0.,1.);vec3 c=mix(vec3(1.,.95,.747),vec3(.39,.777,.95),sqrt(h));gl_FragColor=vec4(c,1.);}`,
  }),
)
scene.add(sky)
function group(parent, x = 0, y = 0, z = 0) {
  let g = new T.Group()
  parent.add(g)
  g.position.set(x, y, z)
  return g
}
let pts = [],
  cols = [],
  winds = [],
  wind = 0
function bake(parent = scene) {
  let geo = new T.BufferGeometry()
  for (let [name, arr, num] of [
    ['position', pts, 3],
    ['tint', cols, 3],
    ['sway', winds, 1],
  ])
    geo.setAttribute(name, new T.Float32BufferAttribute(arr, num))
  let mesh = new T.Mesh(geo, mat)
  parent.add(mesh)
  pts = []
  cols = []
  winds = []
  wind = 0
  return mesh
}
const sun = V(-0.56, 0.78, 0.31).normalize()
function tri(a, b, c, col, k = 1) {
  pts.push(...a, ...b, ...c)
  winds.push(wind, wind, wind)
  let r = ((col >> 16) * k) / 255,
    g = (((col >> 8) & 255) * k) / 255,
    bl = ((col & 255) * k) / 255
  for (let i = 0; i < 3; i++) cols.push(r, g, bl)
}
function quad(a, b, c, d, col, k = 1) {
  tri(a, b, c, col, k)
  tri(a, c, d, col, k)
}
let spheres = {}
function blob(x, y, z, w, h, d, col, detail = 0, angle = 0, shade = 0.22, tilt = 0) {
  let sp = (spheres[detail] ??= new T.IcosahedronGeometry(1, detail).attributes.position),
    cs = cos(angle),
    sn = sin(angle)
  let points = []
  for (let i = 0; i < sp.count; i++) {
    let a = sp.getX(i) * w,
      b = sp.getY(i) * h,
      c = sp.getZ(i) * d,
      u = a * cs - b * sn
    points.push([x + u * cos(tilt) - c * sin(tilt), y + b * cs + a * sn, z + c * cos(tilt) + u * sin(tilt)])
    if (points.length == 3) {
      let [l, m, n] = points,
        N = vec(m)
          .sub(vec(l))
          .cross(vec(n).sub(vec(l)))
          .normalize()
      tri(l, m, n, col, 1 + shade * (Math.round(N.dot(sun) * 3) / 3 - 0.22))
      points = []
    }
  }
}
function limb(path, color, n = 8, rough = 0) {
  let prev, ax
  const strips = Array.from({ length: n }, () => rnd(-rough, rough))
  for (let j = 0; j < path.length; j++) {
    let p = vec(path[j]),
      D = vec(path[min(j + 1, path.length - 1)])
        .sub(vec(path[max(0, j - 1)]))
        .normalize()
    ax = ax || (abs(D.y) < 0.88 ? V(0, 1, 0) : V(1, 0, 0))
    let ay = D.clone().cross(ax).normalize()
    ax = ay.clone().cross(D).normalize()
    let ring = []
    for (let i = 0; i < n; i++) {
      let a = (i * tau) / n,
        r = path[j][3]
      ring.push(
        p
          .clone()
          .addScaledVector(ax, r * cos(a))
          .addScaledVector(ay, r * sin(a))
          .toArray(),
      )
    }
    for (let i = 0; i < n; i++) {
      let k = (i + 1) % n
      if (j == 0 || j == path.length - 1) tri(p.toArray(), ring[i], ring[k], color, j == 0 ? 0.8 : 1.04)
      if (prev) {
        let N = vec(ring[i]).add(vec(ring[k])).multiplyScalar(0.5).sub(p).normalize(),
          v = 0.94 + 0.235 * N.dot(sun) + strips[i]
        quad(prev[i], prev[k], ring[k], ring[i], color, v)
      }
    }
    prev = ring
  }
}
function twig(a, b, r, c, end = r, n = 5) {
  limb(
    [
      [...a, r],
      [...b, end],
    ],
    c,
    n,
  )
}
function scatter(n, f, lo = 0, hi = 1) {
  for (let i = 0; i < n; i++) {
    let r = rnd(lo, hi),
      a = rnd(0, tau)
    f(r * cos(a), r * sin(a), r, a, i)
  }
}
