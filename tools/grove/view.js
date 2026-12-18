let chase = 0.65,
  autoTime = 0
function move(dt) {
  if (mode !== 3) return
  let dx = keys.has('KeyD') - keys.has('KeyA'),
    dz = keys.has('KeyS') - keys.has('KeyW')
  if (!dx && !dz) return
  let p = walk.clone().add(
    V(dx, 0, dz)
      .normalize()
      .applyAxisAngle(V(0, 1, 0), theta)
      .multiplyScalar(dt * 2.65),
  )
  p.y = 0
  p.setLength(min(7.87, max(1.57, p.length())))
  p.y = 1.65
  walk.copy(p)
}
function step(dt) {
  if (!paused) {
    age += dt
    autoTime += dt
    time = muted ? (time + dt) % 32 : $('sound').currentTime % 32
    climateStep(dt)
    flockStep(dt)
  }
  move(dt)
  chase = mix(chase, 0.61 + male.air * 1.12, 1 - Math.exp(-dt * 4.6))
}
function render(m = mode) {
  clock.value = age
  clouds.rotation.y = age * 0.0024
  const f = autoTime % 36
  let follow = m === 0 ? ease((f - 2.5) / 4.6) * (1 - ease((f - 27) / 6)) : m === 1 || m === 3 ? 0 : 1
  let focus = male.pos.clone().add(V(0, 0.054, 0))
  if (m === 5) focus = spot(3).add(V(0, 0.037, 0))
  let goal = V(0, 5.7 * sizeFactor, 0).lerp(focus, 1 - pow(1 - follow, 2.45))
  let d = m === 5 ? 0.31 : m === 4 ? 1.22 : chase
  let wide = max(27.6, 30 / max(1.18, cam.aspect)) * max(1, sizeFactor)
  let dist = wide * pow(d / wide, follow) * zoom
  let az = theta + (m === 0 ? 0.17 * sin(age * 0.24) : 0)
  let angle = min(1.49, max(-0.87, mix(0.214, m === 5 ? 0.375 : m === 4 ? 0.17 : 0.131, follow) + elev))
  cam.position.set(dist * cos(angle) * sin(az), dist * sin(angle), dist * cos(angle) * cos(az)).add(goal)
  cam.position.y = max(0.164, cam.position.y)
  if (m === 3) {
    cam.position.copy(walk)
    let pitch = max(-1.48, min(1.48, 0.43 + elev))
    goal.copy(walk).add(V(-sin(theta) * cos(pitch), sin(pitch), -cos(theta) * cos(pitch)))
  }
  let half = m === 3 ? 37 : m === 4 ? 31 : 21
  cam.fov =
    (360 / PI) * Math.atan(Math.tan((half * PI) / 180) * max(1, 1.18 / cam.aspect) * (m === 3 ? zoom : 1))
  cam.updateProjectionMatrix()
  cam.lookAt(goal)
  sky.position.copy(cam.position)
  cutaway.value = follow > 0.65 ? 1 : 0
  sight.value.copy(focus)
  climate(month, age, freeze, wet)
  illuminate(hour)
  R.setRenderTarget(target)
  R.render(scene, cam)
  R.setRenderTarget(null)
  R.render(post, quadCam)
  glow()
  if (innerWidth && innerHeight && !R.getContext().isContextLost()) $('startup').hidden = true
}
canvas.addEventListener('webglcontextlost', event => {
  event.preventDefault()
  showStartupError('Graphics were interrupted. Restoring Cardinal Grove…')
})
canvas.addEventListener('webglcontextrestored', () => location.reload())
function resize() {
  if (!innerWidth || !innerHeight) return
  const k = min(640, max(360, (288 * innerHeight) / innerWidth)) / innerHeight
  let W = Math.round(innerWidth * k),
    H = Math.round(innerHeight * k)
  R.setSize(W, H, false)
  target.setSize(W, H)
  res.value.set(W, H)
  cam.aspect = W / H
}
window.onresize = resize
window.addEventListener('pageshow', resize)
document.addEventListener('visibilitychange', () => { if (!document.hidden) resize() })
resize()
