const skyCover = { value: 0 }, mist = { value: 0 }
let report = null, locationRequest = 0, refreshWeather, weatherQuery
const weatherStatus = $('conditions')
const snowing = () => report ? report.snow : month === 3

function parseWeather(current, now) {
  const {time, temperature_2m: temp, precipitation: amount, snowfall, weather_code: code,
    cloud_cover: cover, wind_speed_10m: speed, snow_depth: depth} = current
  if (![time, temp, amount, snowfall, code, cover, speed].every(Number.isFinite) ||
      cover < 0 || cover > 100 || speed < 0 || amount < 0 || snowfall < 0 ||
      now - time * 1000 > 3600000 || time * 1000 - now > 1200000) throw Error('Unavailable weather')
  const snow = snowfall > 0 || [71,73,75,77,85,86].includes(code)
  const fog = code === 45 || code === 48
  const storm = code >= 95
  const rain = !snow && (amount > 0 || code >= 51)
  const strength = rain || snow ? Math.min(1, .28 + Math.sqrt(amount + snowfall) * .48 + (storm ? .32 : 0)) : 0
  const name = storm ? 'Thunderstorm' : snow ? 'Snow' : rain ? (code < 60 ? 'Drizzle' : 'Rain') :
     fog ? 'Fog' : cover >= 85 ? 'Overcast' : cover > 20 ? 'Partly cloudy' : 'Clear'
  return {time, temp, speed, cover, name, snow, fog, storm, strength, groundSnow: depth > .003 || (snow && temp <= 1)}
}

function leaveWeather() {
  locationRequest++
  clearTimeout(refreshWeather)
  weatherQuery?.abort()
  report = null
  front = age + 42
  weatherStatus.textContent = 'Simulated weather · Click above to change it.'
}

async function loadWeather(token) {
  if (!place || token !== locationRequest) return
  const [lat, lon] = place.map(v => v.toFixed(2))
  const params = new URLSearchParams({
    latitude: lat, longitude: lon, timeformat: 'unixtime',
    current: 'temperature_2m,precipitation,snowfall,weather_code,cloud_cover,wind_speed_10m,snow_depth'
  })
  const controller = new AbortController()
  weatherQuery = controller
  const timeout = setTimeout(() => controller.abort(), 12000)
  try {
    const res = await fetch('https://api.open-meteo.com/v1/forecast?' + params, {
      signal: controller.signal, referrerPolicy: 'no-referrer', credentials: 'omit', cache: 'no-store'
    })
    if (!res.ok) throw Error()
    const data = await res.json()
    if (token !== locationRequest) return
    report = parseWeather(data.current, Date.now())
    forecast = report.strength
    front = Infinity
    const stamp = new Date(report.time * 1000).toLocaleTimeString([], {hour:'2-digit', minute:'2-digit'})
    weatherStatus.textContent = 'Live · ' + report.temp.toFixed(1) + ' °C · ' + Math.round(report.speed) +
      ' km/h wind · ' + report.cover + '% cloud · ' + stamp
  } catch {
    if (token !== locationRequest) return
    report = null
    front = age + 20
    forecast = 0
    weatherStatus.textContent = 'Weather unavailable · Simulating until the next check in 2 minutes.'
  } finally {
    clearTimeout(timeout)
    if (token === locationRequest) {
      updatePanel()
      refreshWeather = setTimeout(() => loadWeather(token), report ? 900000 : 120000)
    }
  }
}

function startLocal(lat, lon, token) {
  if (token !== locationRequest) return
  place = [lat, lon]
  setSky(0)
  weatherStatus.textContent = 'Getting weather from Open-Meteo…'
  updatePanel()
  loadWeather(token)
}
function locate() {
  if (!navigator.geolocation) return toast('Location unavailable. Enter coordinates in the sky panel.')
  leaveWeather()
  const token = locationRequest
  weatherStatus.textContent = 'Waiting for location permission…'
  navigator.geolocation.getCurrentPosition(
    p => startLocal(p.coords.latitude, p.coords.longitude, token),
    () => {
      if (token !== locationRequest) return
      weatherStatus.textContent = 'Location unavailable · Simulated weather. Enter coordinates below to use live conditions.'
      $('coords').open = true
    },
    { enableHighAccuracy: false, maximumAge: 600000, timeout: 12000 },
  )
}
$('setPlace').onclick = () => {
  const lat = $('latitude').valueAsNumber, lon = $('longitude').valueAsNumber
  if (!(Math.abs(lat) <= 90 && Math.abs(lon) <= 180)) return toast('Enter latitude and longitude in degrees.')
  leaveWeather()
  startLocal(lat, lon, locationRequest)
  $('coords').open = false
  $('latitude').value = $('longitude').value = ''
}
