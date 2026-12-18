const seasonID = { value: 0 },
  rainAmt = { value: 0 },
  frozen = { value: 0 },
  breeze = { value: 1 }
function uniforms(obj, items) {
  Object.assign(obj.uniforms, items)
}
const sight = { value: V() },
  cutaway = { value: 0 }
function variant(kind) {
  const m = mat.clone()
  uniforms(m, { t: clock, birdSpot, seasonID, rainAmt, breeze, sight, cutaway })
  m.vertexShader =
    'uniform float breeze;\n' +
    m.vertexShader.replace('p.x+=sway*', 'p.x+=sway*breeze*').replace('p.y+=sway*', 'p.y+=sway*breeze*')
  m.fragmentShader =
    'uniform float seasonID,rainAmt,cutaway; uniform vec3 sight;\n' +
    m.fragmentShader
      .replace(
        'vec3 col=c;',
        `
 vec3 col=c;
 if(cutaway>.5&&${kind}!=4){
 vec3 sightline=sight-cameraPosition;
 float len=length(sightline);
 vec3 dir=sightline/max(.001,len);
 vec3 q=world-cameraPosition;
 float along=dot(q,dir);
 if(along<len-.043&&length(q-dir*along)<.04+min(.28,len*.23))discard;
 }
 float g=c.g;
 bool green=c.g>c.r*.96&&c.g>c.b;
 float l=dot(c,vec3(.3,.55,.15));
 vec3 N=normalize(cross(dFdx(world),dFdy(world)));
 float patchiness=sin(world.x*.87+world.z*.83)+.49*sin(world.y*3.+world.z);
 float S=seasonID;
 if(${kind}==1){
 if(S==0.){
 float blooms=smoothstep(-.32,.05,patchiness+.43*(world.y-10.)+.75*(g-.5))*smoothstep(8.7,9.65,world.y);
 col=mix(c*vec3(1.12,1.09,.93),mix(vec3(.56,.21,.34),vec3(1.26,1.06,1.04),clamp(g*1.47-.32,0.,1.)),blooms);
 }
 if(S==2.){
 vec3 fire=mix(vec3(.48,.105,.105),vec3(1.23,.42,.075),clamp((g-.24)*1.62,0.,1.));
 vec3 gold=mix(vec3(.62,.21,.06),vec3(1.18,.904,.142),clamp((g-.25)*1.65,0.,1.));
 col=mix(fire,gold,smoothstep(-.18,.79,patchiness+.26*(world.y-10.)));
 }
 }else if(${kind}==2){
 if(S==2.&&green)col=mix(vec3(.34,.134,.096),vec3(1.,.745,.132),g*1.1+patchiness*.12);
 if(S==3.){
 col=mix(vec3(.117,.195,.29),vec3(.511,.692,.78),l);
 if(N.y>.13||world.y>.85)col=mix(vec3(.616,.747,.887),vec3(1.1,1.11,1.11),max(l,N.y));
 }
 }else if(${kind}==3){
 if(S==3.)col=mix(vec3(.23,.383,.51)+l*.38,vec3(.89,.955,1.),smoothstep(.1,.31,N.y+sin(world.y*1.86)*.12));
 if(S==2.)col=mix(c,c*vec3(1.67,1.02,.67),.75+.25*patchiness);
 }else if(${kind}==4){
 vec2 woodUV=abs(N.y)<.55&&length(world.xz)<1.15?vec2(world.x+world.z,world.y):vec2(world.z+world.y,world.x);
 vec2 grain=floor(woodUV*vec2(19.,2.7)+sin(woodUV.y*3.)*.65);
 float b=fract(sin(dot(grain,vec2(33.,17.)))*2977.);
 col*=.96+.09*step(.76,b)-.08*step(b,.12);
 if(S==3.){
 col=col*vec3(.71,.75,.87)+vec3(.035,.044,.082);
 if(N.y>.44+.06*b&&world.y>.06)col=mix(vec3(.67,.78,.92),vec3(1.,1.,1.),N.y*.86);
 }
 }
 col*=1.-rainAmt*.105;
 `,
      )
      .replace(
        'vec3(.78,.915,.86)',
        '(S==3.?vec3(.81,.883,.995):S==2.?vec3(1.,.848,.647):vec3(.78,.915,.86))',
      )
  return m
}
const crownMat = variant(1),
  lowMat = variant(2),
  bark = variant(4)
foliage.traverse((o) => {
  if (o.isMesh) o.material = crownMat
})
summerTwigs.traverse((o) => {
  if (o.isMesh) o.material = crownMat
})
oak.children.filter((o) => o.isMesh).forEach((o) => (o.material = bark))
const sprigs = scene.children.filter((o) => o.userData.sprig)
sprigs.forEach((o) => (o.material = crownMat))
shrubs.material = tufts.material = lowMat
forest.material = variant(3)
uniforms(sky.material, { seasonID, rainAmt })
sky.material.fragmentShader =
  'uniform float seasonID,rainAmt;' +
  sky.material.fragmentShader.replace(
    'gl_FragColor=vec4(c,1.);',
    `
if(seasonID==2.)c=mix(vec3(1.,.79,.55),vec3(.4,.699,.83),h);
if(seasonID==3.)c=mix(vec3(1.,.866,.827),vec3(.465,.656,.883),sqrt(h));
c=mix(c,vec3(.78,.82,.86)-h*.21,rainAmt*.74);
gl_FragColor=vec4(c,1.);`,
  )
grass.material = new T.ShaderMaterial({
  uniforms: { seasonID, rainAmt, lawn: { value: lawnTex } },
  vertexShader:
    'varying vec2 v;void main(){v=uv;gl_Position=projectionMatrix*modelViewMatrix*vec4(position,1.);}',
  fragmentShader: `varying vec2 v;uniform sampler2D lawn;uniform float seasonID,rainAmt;
void main(){
 vec3 c=texture2D(lawn,v).rgb;
 float r=length(v-.5)*16.;
 if(seasonID==0.)c*=vec3(.96,1.,1.08);
 if(seasonID==2.)c=mix(c,vec3(c.g*1.19,c.g*.83,c.b*.56),smoothstep(-.11,.071,c.g-c.r));
 if(seasonID==3.5)c*=vec3(.82,.69,.72);
 if(seasonID==3.){
 float shadow=clamp((c.g-.32)*1.84,0.,1.);
 c=mix(vec3(.496,.653,.803),vec3(.97,.997,1.),shadow);
 if(c.r>.1&&abs(r-4.72)<.49)c*=vec3(.83,.89,.95);
 }
 gl_FragColor=vec4(c*(1.-rainAmt*.17),1.);
}`,
})
uniforms(water.material, { seasonID, rainAmt, frozen })
water.material.fragmentShader =
  'uniform float seasonID,rainAmt,frozen;' +
  water.material.fragmentShader.replace(
    'gl_FragColor=vec4(c,1.);',
    `
 if(seasonID==2.)c=mix(c,vec3(.385,.557,.637)+.2*n,.48);
 if(rainAmt>.001){
 vec2 g=floor(p*1.1);
 float h=hash(g),f=fract(2.2*t+h*17.);
 float radius=length(fract(p*1.1)-.5);
 c=mix(c,c*vec3(.65,.79,.93),rainAmt);
 if(abs(radius-f*.42)<.038&&h<.67)c+=.27*(1.-f)*rainAmt;
 }
 if(frozen>.0){
 vec2 uv=p*.229+sin(p.yx*1.4)*.037;
 vec2 id=floor(uv);
 float a=8.,b=8.,tint=0.;
 for(int x=-1;x<=1;x++)for(int y=-1;y<=1;y++){
 vec2 o=id+vec2(float(x),float(y));float h=hash(o);
 float dist=length(o+vec2(h,hash(o+7.4))*.82+.09-uv);
 if(dist<a){b=a;a=dist;tint=h;}else b=min(b,dist);
 }
 float iceEdge=7.+frozen*37.+sin(atan(p.x,p.y)*11.)*.63+(1.-tint)*1.4;
 float diff=iceEdge-d;
 vec3 ice=mix(vec3(.436,.71,.88),vec3(.79,.925,.978),.73*tint+.24*a);
 ice+=.06*step(.81,cos(p.x*.68+p.y*3.7));
 if(b-a<.014+tint*.015)ice+=.152;
 if(b-a<.006)ice=vec3(.966,1.,1.);
 if(d<8.28+.18*tint||abs(diff)<.28)ice=vec3(.903,.968,1.);
 c=mix(c,ice,smoothstep(-.16,.1,diff));
 }
 gl_FragColor=vec4(c,1.);`,
  )
