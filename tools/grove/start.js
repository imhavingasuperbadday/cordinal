if (location.hash === '#test') {
  window.sim = {
    male,
    mate,
    progress,
    solar,
    flock,
    command,
    keys,
    step,
    render,
    spot,
    walk,
    mode: (m) => (mode = m),
    sky: (h) => {
      hour = h
      setSky(0)
    },
    get: () => ({ age, hour, night, wet, mode, linked, scale: sizeFactor }),
    advance: (n) => {
      for (let j = 0; j < Math.round(n * 60); j++) step(1 / 60)
    },
  }
  window.draw = (t = 0, m = 1, s = 1, h = 15, i = 1, r = 0) => {
    month = s
    freeze = i
    hour = h
    setSky(0)
    wet = forecast = r
    front = Infinity
    while (t - age > 0.0001) step(min(1 / 48, t - age))
    hour = h
    setSky(0)
    render(m)
    return canvas.toDataURL()
  }
  render()
} else initControls()
