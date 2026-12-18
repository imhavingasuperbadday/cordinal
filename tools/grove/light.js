// The sun and moon share a directional depth pass. Reconstruct visible positions
// in the low-resolution pass so foliage, birds and the shore receive shadows.
const lightCam = new T.OrthographicCamera(-14, 14, 14, -14, 0.15, 78)
const shadeMap = new T.WebGLRenderTarget(1536, 1536, { depthTexture: new T.DepthTexture(1536, 1536) })
const lightDepth = new T.ShaderMaterial({
  side: T.DoubleSide,
  uniforms: { t: clock, breeze },
  vertexShader: `
attribute float sway;uniform float t,breeze;
void main(){
vec3 p=position;
p.x+=sway*breeze*(.66*sin(t*1.64+p.z*.78+p.x*.62)+.34*cos(t*3.1+p.y*2.));
p.y+=sway*breeze*.36*sin(t*2.1+p.x+p.z);
gl_Position=projectionMatrix*modelViewMatrix*vec4(p,1.);}`,
  fragmentShader: 'void main(){gl_FragColor=vec4(1.);}',
})
lightDepth.defaultAttributeValues = { sway: [0] }
const lightData = {
  daylight: { value: 1 },
  dusk: { value: 0 },
  sunDir: { value: V() },
  lightDir: { value: V() },
  overcast: skyCover,
  mist,
  tick: clock,
}
const lightDecl = 'uniform vec3 sunDir,lightDir; uniform float daylight,dusk,overcast,tick,mist;\n'
const composite = post.children[0].material
const inverseVP = new T.Matrix4(),
  lightVP = new T.Matrix4()
uniforms(composite, {
  ...lightData,
  inv: { value: inverseVP },
  vp: { value: lightVP },
  mapZ: { value: shadeMap.depthTexture },
})
composite.fragmentShader =
  lightDecl +
  `
uniform mat4 inv,vp;uniform sampler2D mapZ;
float shadow(vec3 world){
 vec3 p=(vp*vec4(world,1.)).xyz*.5+.5;
 if(max(abs(p.x-.5),abs(p.y-.5))>.498)return 0.;
 float value=0.;
 for(int i=-1;i<=1;i++)for(int j=-1;j<=1;j++)
 value+=step(textureLod(mapZ,p.xy+vec2(float(i),float(j))*.00072,0.).r+.00069,p.z);
 return value/9.;
}
` +
  composite.fragmentShader.replace(
    ' c*=1.04',
    `
 vec4 w=inv*vec4(v*2.-1.,texture2D(depth,v).r*2.-1.,1.);
 vec3 world=w.xyz/w.w;
 if(length(world)<98.){
 float sh=shadow(world);
 vec3 N=normalize(cross(dFdx(world),dFdy(world)));
 float lit=clamp(dot(N,lightDir),0.,1.);
 float power=(1.-.81*overcast);
 vec3 warm=mix(vec3(1.),vec3(1.21,.721,.44),dusk);
 vec3 direct=(.83+.27*lit)*warm;
 vec3 diffuse=vec3(.59,.68,.819);
 vec3 noon=mix(vec3(.90,.952,1.),mix(direct,diffuse,sh*.91),power);
 vec3 night=vec3(.322,.386,.59)*(.96+.38*lit-.32*sh);
 c=c*mix(night,noon,daylight)+vec3(.012,.022,.071)*(1.-daylight);
 c+=vec3(.38,.132,.043)*dusk*(1.-sh)*power*smoothstep(11.,46.,d);
 if(world.y<-.16&&length(world.xz)>7.95){
 vec3 ray=normalize(world-(inv*vec4(0.,0.,1.,1.)).xyz);
 float shine=pow(max(0.,dot(normalize(world.xz),normalize(lightDir.xz))),64.);
 c+=vec3(1.,.71,.36)*dusk*shine*(.21+.23*sin(world.z*14.+tick*3.))*(1.-overcast);
 }
 }
 c=mix(c,mix(vec3(.175,.21,.29),vec3(.77,.8,.83),daylight),mist*smoothstep(.5,29.,d));
 c*=1.04`,
  )
uniforms(sky.material, lightData)
sky.material.fragmentShader =
  lightDecl +
  `
varying vec3 dir;
float hashS(vec2 p){return fract(sin(dot(p,vec2(128.34,34.23)))*4398.15);}
void main(){
 vec3 n=normalize(dir);
 float h=clamp(n.y,0.,1.);
 float sunDist=length(n-sunDir);
 vec3 moon=normalize(vec3(-.52,.305,-.89));
 float md=length(n-moon);
 vec3 midnight=mix(vec3(.189,.205,.375),vec3(.023,.043,.129),smoothstep(0.,.47,h));
 vec2 cell=vec2(atan(n.z,n.x),asin(n.y))*118.;
 float star=hashS(floor(cell));
 if(star>.922&&length(fract(cell)-.5)<.14+.079*sin(370.*star+tick*2.)){
 midnight+=vec3(.99,.95,.78)*(.45+.5*star)*smoothstep(.045,.16,h);
 }
 midnight+=vec3(.37,.49,.62)*exp(-md*10.);
 if(md<.035)midnight=vec3(.975,.993,1.);
 vec3 day=mix(vec3(1.,.966,.797),vec3(.269,.706,.986),sqrt(min(1.,h*1.68)));
 vec3 sunset=mix(vec3(1.,.555,.216),vec3(.857,.294,.347),smoothstep(.01,.24,h));
 sunset=mix(sunset,vec3(.207,.154,.412),smoothstep(.13,.64,h));
 day=mix(day,sunset,dusk);
 vec3 c=mix(midnight,day,daylight);
 c+=vec3(1.,.682,.31)*exp(-sunDist*6.)*1.23;
 if(sunDist<.047)c=vec3(1.,.984,.777);
 c=mix(c,mix(vec3(.08,.12,.218),vec3(.706,.773,.83)-.2*h,daylight),overcast*.83);
 gl_FragColor=vec4(c,1.);
}`
const motes = new T.BufferGeometry(),
  seeds = []
for (let i = 0; i < 170; i++) seeds.push(rnd(-7, 7), rnd(0.2, 2.66), rnd(-5.6, 6.8))
motes.setAttribute('position', new T.Float32BufferAttribute(seeds, 3))
const fireflies = new T.Points(
  motes,
  new T.ShaderMaterial({
    depthTest: false,
    transparent: true,
    blending: T.AdditiveBlending,
    depthWrite: false,
    uniforms: lightData,
    vertexShader:
      lightDecl +
      `varying float pulse;
void main(){
vec3 p=position;float a=p.x*5.+p.z;
p+=vec3(sin(tick*.96+a),.42*cos(tick*.82+a),cos(.57*tick+a))*.64;
pulse=(1.-daylight)*(.11+.89*pow(.5+.5*sin(tick*2.27+a),4.))*(1.-overcast*.84);
vec4 v=modelViewMatrix*vec4(p,1.);
gl_Position=projectionMatrix*v;gl_PointSize=clamp(132./-v.z,3.,31.);
}`,
    fragmentShader: `varying float pulse;void main(){float d=length(gl_PointCoord-.5);gl_FragColor=vec4(1.,.98,.277,pulse*(exp(-d*7.)+.9*step(d,.107)));}`,
  }),
)
// Draw glows after the lighting pass, sharing the scene depth through a depth comparison.
fireflies.material.uniforms.sceneZ = { value: target.depthTexture }
fireflies.material.uniforms.res = res
fireflies.material.fragmentShader =
  'uniform sampler2D sceneZ;uniform vec2 res;' +
  fireflies.material.fragmentShader.replace(
    'float d=',
    'if(texture2D(sceneZ,gl_FragCoord.xy/res).r<gl_FragCoord.z-.000005)discard;float d=',
  )
const overlay = new T.Scene()
overlay.add(fireflies)
function illuminate(h) {
  let phase = ((h - 6) * tau) / 24,
    alt = sin(phase)
  const { sunDir, lightDir, daylight, dusk } = lightData
  sunDir.value.set(-0.46 * cos(phase), alt, -0.89 + 0.55 * alt).normalize()
  if (localSun) {
    sunDir.value.copy(localSun)
    alt = localSun.y
  }
  daylight.value = ease((alt + 0.15) / 0.325)
  dusk.value = (1 - ease((abs(alt) - 0.027) / 0.39)) * (1 - skyCover.value * 0.7)
  lightDir.value.copy(sunDir.value)
  lightDir.value.y = max(0.105, abs(lightDir.value.y))
  lightDir.value.lerp(V(-0.52, 0.48, -0.89), 1 - daylight.value).normalize()
  lightCam.position
    .copy(lightDir.value)
    .multiplyScalar(35)
    .add(V(0, 5, 0))
  lightCam.lookAt(0, 5, 0)
  lightCam.updateMatrixWorld()
  lightVP.multiplyMatrices(lightCam.projectionMatrix, lightCam.matrixWorldInverse)
  cam.updateMatrixWorld()
  inverseVP.multiplyMatrices(cam.matrixWorld, cam.projectionMatrixInverse)
  const hidden = [sky, clouds, forest, water, flakes, drops, grass, tufts, blooms]
  const shown = hidden.filter((x) => x.visible)
  for (let o of shown) o.visible = false
  scene.overrideMaterial = lightDepth
  R.setRenderTarget(shadeMap)
  R.render(scene, lightCam)
  scene.overrideMaterial = null
  for (let o of shown) o.visible = true
}
function glow() {
  if (month === 3 || lightData.daylight.value > 0.98) return
  R.autoClear = false
  R.render(overlay, cam)
  R.autoClear = true
}
