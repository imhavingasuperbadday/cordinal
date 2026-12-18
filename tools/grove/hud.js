function initControls() {
  const sound = $('sound'),
    audio = $('audio'),
    camera = $('camera'),
    pause = $('pause'),
    fly = $('fly'),
    full = $('full')
  const icons = {
    on: 'M1 6h3V5h1V4h1V3h2v10H6v-1H5v-1H4v-1H1z M10 6h2v4h-2z M12 3h2v2h-2zM14 5h2v6h-2zM12 11h2v2h-2z',
    off: 'M1 6h3V5h1V4h1V3h2v10H6v-1H5v-1H4v-1H1z M10 5h2v2h-2zM14 5h2v2h-2zM12 7h2v2h-2zM10 9h2v2h-2zM14 9h2v2h-2z',
    cam: 'M0 5h4V3h7v2h5v9H0z M5 7v5h6V7z M7 8h2v3H7z',
    fly: 'M0 2h3v1h2v1h2v2h1v1h2V6h1V5h3v1h2v1h-2v3h-2v1h-2v1H6v1H2v-1h1v-2h2V9H3V7H2V5H1V4H0z',
    pause: 'M3 2h4v12H3zM9 2h4v12H9z',
    play: 'M3 2h2v1h2v1h2v1h2v1h2v1h2v2h-2v1h-2v1H9v1H7v1H5v1H3z',
    full: 'M1 1h6v2H3v4H1z M9 1h6v6h-2V3H9z M1 9h2v4h4v2H1z M13 9h2v6H9v-2h4z',
  }
  function label(btn, icon, txt) {
    btn.innerHTML =
      '<svg viewBox="0 0 16 16" aria-hidden="true"><path fill-rule="evenodd" d="' +
      icons[icon] +
      '"/></svg>' +
      (txt ? '<span>' + txt + '</span>' : '')
    btn.setAttribute('aria-label', txt || btn.title)
  }
  const seasons = ['Spring', 'Summer', 'Fall', 'Winter']
  const paths = [
    'M6 1h4v4h2V4h3v5h-4v2h2v4H8v-4H7v4H3v-4h2V9H1V4h3v1h2z M7 6v3h2V6z',
    'M7 0h2v3H7z M7 13h2v3H7z M0 7h3v2H0z M13 7h3v2h-3z M2 2h2v2H2z M12 2h2v2h-2z M2 12h2v2H2z M12 12h2v2h-2z M6 4h4v1h1v1h1v4h-1v1h-1v1H6v-1H5v-1H4V6h1V5h1z',
    'M14 1v9h-2v2h-2v1H5l-3 3-1-1 3-4V6h2V4h3V3h3V1z M5 10l1 1 6-7z',
    'M7 0h2v3h2v2H9v2h3V5h2v2h2v2h-2v2h-2V9H9v2h2v2H9v3H7v-3H5v-2h2V9H4v2H2V9H0V7h2V5h2v2h3V5H5V3h2z',
  ]
  const homePage = $('field'),
    drawer = $('drawer'),
    drawerBtn = $('family'),
    clockBtn = $('clockBtn')
  const fmt = (h) =>
    [Math.floor(h) % 24, Math.floor(h * 60) % 60].map((x) => String(x).padStart(2, '0')).join(':')
  function close() {
    drawer.hidden = true
    homePage.hidden = true
  }
  let tHint
  toast = (text) => {
    clearTimeout(tHint)
    $('hint').textContent = text
    $('hint').classList.add('active')
    tHint = setTimeout(() => $('hint').classList.remove('active'), 3400)
  }
  const names = ['Auto', 'Grove', 'Bird', 'Human', 'Cardinal', 'Chicks']
  function reset() {
    theta = 0
    elev = 0
    zoom = 1
    walk.set(0, 1.65, 6.23)
  }
  selectView = (i) => {
    if (mode === 4 && i !== 4 && male.state === 'manual') home(male, 0)
    mode = i
    autoTime = 0
    reset()
    keys.clear()
    close()
    refresh()
    if (i === 3) toast('WASD to walk · Drag to look · Scroll to zoom')
    if (i === 4)
      toast(
        night
          ? 'The cardinal sleeps at night. Choose daylight to fly.'
          : 'WASD to fly · Space to climb · Shift to glide down · N to nest',
      )
  }
  function season(i) {
    leaveWeather()
    place = null
    localSun = null
    month = i
    forecast = i === 0 || i === 3 ? 1 : 0
    freeze = 0
    front = age + 39
    if (mode === 0) selectView(1)
    refresh()
  }
  function switchWeather() {
    leaveWeather()
    forecast = forecast > 0.05 ? 0 : 1
    front = age + 49
    refresh()
  }
  function setHour(h) {
    leaveWeather()
    place = null
    hour = h
    setSky(0)
    refresh()
  }
  let idleTimer
  function show() {
    document.body.classList.remove('idle')
    clearTimeout(idleTimer)
    if (!muted && !paused)
      idleTimer = setTimeout(() => {
        if (drawer.hidden && homePage.hidden) document.body.classList.add('idle')
      }, 4500)
  }
  function refresh() {
    updatePanel()
    label(audio, muted ? 'off' : 'on', muted ? 'Sound on' : 'Mute')
    audio.setAttribute('aria-pressed', String(!muted))
    label(camera, 'cam', mode === 3 || mode === 4 ? 'View' : names[mode])
    label(pause, paused ? 'play' : 'pause', '')
    label(full, 'full', '')
    label(fly, 'fly', 'Cardinal')
    fly.setAttribute('aria-pressed', String(mode === 4))
    $('walk').setAttribute('aria-pressed', String(mode === 3))
    show()
  }
  updatePanel = () => {
    const day = seasons[month]
    const labelClock = (place ? 'Local · ' : '') + fmt(hour) + '  ' + day
    if (clockBtn.textContent !== labelClock) clockBtn.textContent = labelClock
    const weatherName = forecast > 0.05 ? (month === 3 ? 'Snow' : 'Rain') : 'Clear'
    $('weather').textContent = report ? report.name + ' · Override' : weatherName
    $('local').textContent = place ? 'Leave local sky' : 'Use local sky'
    $('time').value = hour
    $('local').setAttribute('aria-pressed', String(!!place))
    for (let i = 0; i < 4; i++) $('season' + i).setAttribute('aria-pressed', String(i === month))
    $('treeHeight').textContent = (sizeFactor * 14).toFixed(2) + ' m'
    $('score').textContent = linked
      ? 'Cordinal · ' +
        progress.points.toLocaleString(undefined, { minimumFractionDigits: 2, maximumFractionDigits: 2 }) +
        ' pts'
      : location.protocol === 'file:'
        ? 'Offline · Launch with Cordinal to link points'
        : 'Cordinal · Saved points unavailable'
    $('mood').textContent = night
      ? 'Settling in for the night'
      : male.target?.kind === 'hunt'
        ? 'Hunting insects'
        : male.target?.kind === 'circle'
          ? 'Circling the tree'
          : male.target
            ? 'Flying'
            : {
                perch: 'Resting',
                manual: 'Free flight',
                feeding: 'Feeding the chicks',
                eating: 'Eating seeds',
                water: 'Water bath',
                dust: 'Dust bath',
              }[male.state]
    $('adult').value = progress.adult
    $('baby1').value = progress.chicks[0]
    $('baby2').value = progress.chicks[1]
    $('tally').textContent =
      progress.fed +
      (progress.fed === 1 ? ' chick meal · ' : ' chick meals · ') +
      progress.catches +
      (progress.catches === 1 ? ' catch' : ' catches')
  }

  let context, pan, delay, gain, filter
  function spatial() {
    if (!context) return
    const rel = male.pos.clone().sub(cam.position),
      dist = rel.length(),
      now = context.currentTime
    const right = V(1, 0, 0).applyQuaternion(cam.quaternion)
    const tune = (param, v) => param.setTargetAtTime(v, now, 0.056)
    tune(gain.gain, canSing() ? 0.48 / (1 + 0.28 * max(0, dist - 0.65)) : 0)
    tune(pan.pan, min(0.94, max(-0.94, rel.normalize().dot(right))))
    tune(delay.delayTime, min(0.45, dist / 343))
    tune(filter.frequency, 17000 / (1 + 0.071 * dist))
    $('rainSound').volume = 0.64 * wet * (snowing() ? 0 : 1)
    $('windSound').volume = report ? min(.95,.045 + report.speed / 52) : .21 + wet * .24 + (month >= 2 ? .24 : 0)
  }
  function sync() {
    if (!muted && !paused) {
      if (!context) {
        context = new AudioContext()
        pan = context.createStereoPanner()
        delay = context.createDelay(0.5)
        gain = context.createGain()
        filter = context.createBiquadFilter()
        gain.gain.value = 0
        context
          .createMediaElementSource(sound)
          .connect(delay)
          .connect(filter)
          .connect(gain)
          .connect(pan)
          .connect(context.destination)
      }
      context.resume()
      sound.currentTime = time
      spatial()
      for (let a of [sound, $('rainSound'), $('windSound')])
        a.play().catch(() => toast('Enable sound in your browser'))
    } else for (let a of [sound, $('rainSound'), $('windSound')]) a.pause()
    refresh()
  }
  function action(x) {
    if (night || paused) return command(x)
    if (mode !== 4 && !(mode === 3 && x === 'catch')) selectView(x === 'care' ? 5 : x === 'catch' ? 1 : 2)
    close()
    command(x)
  }
  for (let btn of document.querySelectorAll('[data-action]')) btn.onclick = () => action(btn.dataset.action)
  for (let i = 0; i < 4; i++) {
    const btn = $('season' + i)
    icons['s' + i] = paths[i]
    label(btn, 's' + i, seasons[i])
    btn.onclick = () => season(i)
  }
  $('weather').onclick = switchWeather
  $('local').onclick = () => {
    if (place) {
      leaveWeather()
      place = null
      localSun = null
      toast('Using the six-minute grove clock')
      refresh()
    } else locate()
  }
  $('time').oninput = (e) => setHour(+e.target.value)
  for (let el of document.querySelectorAll('[data-hour]')) el.onclick = () => setHour(+el.dataset.hour)
  clockBtn.onclick = () => {
    drawer.hidden = true
    homePage.hidden = !homePage.hidden
  }
  drawerBtn.onclick = () => {
    homePage.hidden = true
    drawer.hidden = !drawer.hidden
    updatePanel()
  }
  $('chicks').onclick = () => selectView(5)
  $('auto').onclick = () => selectView(0)
  $('grove').onclick = () => selectView(1)
  $('watch').onclick = () => selectView(2)
  audio.onclick = () => {
    muted = !muted
    sync()
  }
  pause.onclick = () => {
    paused = !paused
    sync()
  }
  $('walk').onclick = () => selectView(mode === 3 ? 1 : 3)
  camera.onclick = () => selectView(mode === 0 ? 1 : mode === 1 ? 2 : mode === 2 ? 5 : 0)
  fly.onclick = () => selectView(mode === 4 ? 2 : 4)
  if (!document.fullscreenEnabled) full.hidden = true
  full.onclick = () => {
    if (document.fullscreenElement) document.exitFullscreen()
    else document.documentElement.requestFullscreen()
  }
  let drag = null
  canvas.onpointerdown = (e) => {
    close()
    canvas.setPointerCapture(e.pointerId)
    drag = [e.clientX, e.clientY]
  }
  canvas.onpointermove = (e) => {
    if (!drag) return
    theta -= (e.clientX - drag[0]) * 0.006
    elev = Math.min(
      1.05,
      Math.max(mode === 3 ? -1.87 : -0.98, elev + (e.clientY - drag[1]) * (mode === 3 ? -0.005 : 0.005)),
    )
    drag = [e.clientX, e.clientY]
  }
  canvas.onlostpointercapture = () => (drag = null)
  canvas.onwheel = (e) => {
    zoom = min(1.95, max(0.5, zoom * Math.exp(e.deltaY * 0.001)))
    show()
  }
  canvas.ondblclick = reset
  window.onpointermove = window.onpointerdown = show
  window.onkeyup = (e) => keys.delete(e.code)
  window.onblur = () => keys.clear()
  window.onkeydown = (e) => {
    if (e.target.type === "number") return
    if (e.ctrlKey || e.metaKey || e.altKey) return
    if (
      ['KeyW', 'KeyS', 'KeyA', 'KeyD', 'ShiftLeft', 'ShiftRight'].includes(e.code) ||
      (e.code === 'Space' && mode === 4)
    ) {
      if (mode !== 3 && mode !== 4) selectView(3)
      keys.add(e.code)
      e.preventDefault()
      return
    }
    show()
    if (e.repeat) return
    if (/^Digit[1-4]$/.test(e.code)) season(Number(e.code.slice(-1)) - 1)
    let btn = {
      KeyV: $('walk'),
      KeyR: $('weather'),
      KeyP: pause,
      Space: pause,
      KeyC: camera,
      KeyF: fly,
      KeyM: audio,
      KeyG: drawerBtn,
      KeyT: clockBtn,
    }[e.code]
    if (btn) {
      e.preventDefault()
      btn.click()
    }
    let cmd = { KeyB: 'care', KeyE: 'feed', KeyX: 'catch', KeyJ: 'bug', KeyN: 'nest', KeyL: 'bath' }[e.code]
    if (cmd) action(cmd)
    if (e.code === 'Home') reset()
    if (e.code === 'Escape') close()
    if (e.code === 'KeyH') {
      close()
      document.body.classList.add('idle')
    }
  }
  $('returnBall').onclick = () => command('catch')
  let last = null,
    panelAt = 0
  function loop(now) {
    const dt = last === null ? 0 : max(0, min(0.1, (now - last) / 1000))
    step(dt)
    render()
    spatial()
    const ret = $('returnBall')
    ret.hidden = !ball?.returning
    if (!ret.hidden) {
      let ready = age - ball.start >= ball.span * 0.48
      ret.classList.toggle('ready', ready)
      ret.textContent = ready ? 'Catch now [X]' : 'Get ready…'
    }
    if (now >= panelAt) {
      panelAt = now + 230
      updatePanel()
    }
    last = now
    requestAnimationFrame(loop)
  }
  window.addEventListener('pagehide', saveGame)
  step(0)
  render()
  points()
  setInterval(points, 15000)
  refresh()
  requestAnimationFrame(loop)
}
