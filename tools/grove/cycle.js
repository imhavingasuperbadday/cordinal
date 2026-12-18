let age = 0,
  time = 0,
  month = 1,
  freeze = 0,
  muted = true,
  paused = false,
  mode = 0,
  zoom = 1,
  theta = 0,
  elev = 0
let hour = 15.9,
  place = null,
  localSun = null,
  night = false,
  wet = 0,
  forecast = 0,
  front = 39
let toast = () => {},
  updatePanel = () => {},
  selectView = () => {},
  nextSave = 0
const keys = new Set(),
  walk = V(0, 1.65, 6.23)
const progress = { seconds: 0, care: 0, points: 0, chicks: [0.55, 0.62], fed: 0, catches: 0, adult: 0.71 }
let linked = false
const saveKey = 'cardinal-grove-4'
try {
  let data = JSON.parse(localStorage.getItem(saveKey))
  if (data)
    for (let k of Object.keys(progress)) {
      if (k === 'chicks') {
        if (Array.isArray(data[k]) && data[k].length === 2 && data[k].every(Number.isFinite))
          progress[k] = data[k].map(clamp)
      } else if (Number.isFinite(data[k]) && data[k] >= 0) progress[k] = data[k]
    }
} catch {}
function saveGame() {
  try {
    localStorage.setItem(saveKey, JSON.stringify(progress))
  } catch {
    toast('Browser storage unavailable')
  }
}
async function points() {
  if (location.hostname !== '127.0.0.1' || !location.pathname.endsWith('/')) return
  try {
    const result = await fetch('points', {
      headers: { 'X-Grove': '1' },
      cache: 'no-store',
      signal: AbortSignal.timeout(5000),
    })
    const { centi } = await result.json()
    linked = Number.isSafeInteger(centi) && centi >= 0
    if (linked) progress.points = centi / 100
  } catch {
    linked = false
  }
  updatePanel()
}
function scaleAt() {
  return (
    0.927 +
    0.113 * (1 - Math.exp(-progress.seconds / 7200)) +
    0.053 * (1 - Math.exp(-progress.care / 40)) +
    0.067 * (1 - Math.exp(-progress.points / 60000))
  )
}
let sizeFactor = scaleAt()
// NOAA fractional year, equation of time and solar declination, longitude east-positive.
function solar(date, lat, lon) {
  const y = date.getUTCFullYear(),
    start = Date.UTC(y, 0, 1),
    a = (tau * (+date - start - 43200000)) / (Date.UTC(y + 1, 0, 1) - start)
  const eq =
    229.18 *
    (0.000075 + 0.001868 * cos(a) - 0.032077 * sin(a) - 0.014615 * cos(2 * a) - 0.040849 * sin(2 * a))
  const dec =
    0.006918 -
    0.399912 * cos(a) +
    0.070257 * sin(a) -
    0.006758 * cos(2 * a) +
    0.000907 * sin(2 * a) -
    0.002697 * cos(3 * a) +
    0.00148 * sin(3 * a)
  const ha =
    ((date.getUTCHours() * 60 + date.getUTCMinutes() + date.getUTCSeconds() / 60 + eq + 4 * lon - 720) *
      PI) /
    720
  const phi = (lat * PI) / 180,
    alt = sin(phi) * sin(dec) + cos(phi) * cos(dec) * cos(ha)
  const dir = V(-cos(dec) * sin(ha), alt, sin(phi) * cos(dec) * cos(ha) - cos(phi) * sin(dec))
  const season = (Math.floor((date.getMonth() + 1) / 3) + 3 + (lat < 0 ? 2 : 0)) % 4
  return { dir, season }
}
function setSky(dt) {
  if (place) {
    let now = new Date(),
      s = solar(now, ...place)
    localSun = s.dir
    hour = now.getHours() + now.getMinutes() / 60 + now.getSeconds() / 3600
    if (s.season !== month) {
      month = s.season
      freeze = 0
    }
  } else {
    localSun = null
    hour = (hour + dt / 15) % 24
  }
  night = (localSun ? localSun.y : sin(((hour - 6) * tau) / 24)) < -0.061
}
function climateStep(dt) {
  setSky(dt)
  if (age > front) {
    forecast = forecast > 0.1 ? 0 : rnd(0.56, 1)
    front = age + (forecast ? rnd(21, 49) : rnd(49, 118))
  }
  wet += Math.sign(forecast - wet) * min(abs(forecast - wet), dt * 0.132)
  if (report) {
    const targetIce = clamp((-report.temp - 1) / 6)
    freeze += Math.sign(targetIce - freeze) * min(abs(targetIce - freeze), dt / 5.3)
  } else if (month === 3) freeze = min(1, freeze + dt / 5.3)
  progress.seconds += dt
  sizeFactor = mix(sizeFactor, scaleAt(), 1 - Math.exp(-dt * 0.43))
  growth.scale.setScalar(sizeFactor)
  if (!night) {
    progress.adult = max(0, progress.adult - dt / 287)
    for (let i = 0; i < 2; i++) progress.chicks[i] = max(0, progress.chicks[i] - dt / 235)
  }
  if (age >= nextSave) {
    nextSave = age + 7
    saveGame()
  }
}
