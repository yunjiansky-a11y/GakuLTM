// 预览用假桥：在没有游戏/WebView2 的情况下驱动面板，便于调 UI。
(function () {
  const listeners = []
  const started = performance.now()
  let follow = true
  let revision = 3
  let createdSerial = 0
  let markers = false
  let keyboard = false
  let selectedId = 0
  let keyboardRevision = 0
  let gain = 10
  let rigDistance = 6
  let rigMode = 'auto'
  let sceneOverride = false
  let ambientDim = false
  let actorLighting = { found: true, enabled: false, additive: 1, status: '未启用' }

  const lights = [
    { id: 101, name: 'Spot Light', path: 'LiveStage/LightRig/Spot Light', type: 0, enabled: true, active: true, intensity: 2.4, range: 18, angle: 42, color: [1, 0.92, 0.78], pos: [0, 8.5, -6], rot: [32, 0, 0] },
    { id: 102, name: 'Spot Light (1)', path: 'LiveStage/LightRig/Spot Light (1)', type: 0, enabled: true, active: true, intensity: 1.8, range: 16, angle: 38, color: [0.55, 0.75, 1], pos: [5, 8, -4], rot: [28, 40, 0] },
    { id: 103, name: 'Spot Light (2)', path: 'LiveStage/LightRig/Spot Light (2)', type: 0, enabled: true, active: true, intensity: 1.2, range: 14, angle: 35, color: [1, 0.4, 0.75], pos: [-6, 7.5, -3], rot: [24, -42, 0] },
    { id: 104, name: 'Back Light', path: 'LiveStage/LightRig/Back Light', type: 0, enabled: true, active: true, intensity: 3.1, range: 22, angle: 55, color: [1, 1, 1], pos: [0, 9, 6], rot: [40, 180, 0] },
    { id: 105, name: 'Directional Light', path: 'LiveStage/Environment/Directional Light', type: 1, enabled: true, active: true, intensity: 0.85, range: 0, angle: 0, color: [1, 0.97, 0.9], pos: [0, 12, 0], rot: [50, -30, 0] },
    { id: 106, name: 'Geo_Penlightleft', path: 'LiveStage/Props/Geo_Penlightleft', type: 2, enabled: false, active: true, intensity: 0.3, range: 3, angle: 0, color: [0.9, 0.9, 1], pos: [-2, 2, -2], rot: [0, 0, 0] },
  ]

  let tracks = [
    {
      id: 101, name: 'Spot Light', path: 'LiveStage/LightRig/Spot Light', color: [1, 0.92, 0.78],
      intensity: 2.4, range: 18, angle: 42,
      keys: [
        { t: 0, en: true, pos: [0, 8.5, -6], rot: [32, 0, 0] },
        { t: 32, en: true, pos: [0, 8.5, -6], rot: [20, 0, 0] },
        { t: 44, en: true, pos: [-2, 8.5, -6], rot: [45, -30, 0] },
        { t: 58, en: false, pos: [-2, 8.5, -6], rot: [45, -30, 0] },
      ],
    },
    {
      id: 103, name: 'Spot Light (2)', path: 'LiveStage/LightRig/Spot Light (2)', color: [1, 0.4, 0.75],
      intensity: 1.2, range: 14, angle: 35,
      keys: [
        { t: 8, en: true, pos: [-6, 7.5, -3], rot: [24, -42, 0] },
        { t: 36, en: true, pos: [-4, 7.5, -3], rot: [30, -10, 0] },
        { t: 52, en: true, pos: [0, 9, -2], rot: [40, 10, 0] },
      ],
    },
    {
      id: 104, name: 'Back Light', path: 'LiveStage/LightRig/Back Light', color: [1, 1, 1],
      intensity: 3.1, range: 22, angle: 55,
      keys: [
        { t: 0, en: true, pos: [0, 9, 6], rot: [40, 180, 0] },
        { t: 60, en: true, pos: [0, 9, 6], rot: [55, 150, 0] },
      ],
    },
  ]

  let presets = [{ name: '副歌爆闪', size: 1240 }, { name: '安静前奏', size: 980 }]

  function reply(id, result) {
    setTimeout(() => {
      for (const listener of listeners) {
        listener({ data: { v: 1, type: 'response', id, ok: true, result } })
      }
    }, 4)
  }

  function fail(id, message) {
    setTimeout(() => {
      for (const listener of listeners) {
        listener({ data: { v: 1, type: 'response', id, ok: false, error: { code: 'mock', message } } })
      }
    }, 4)
  }

  function state() {
    const time = 40 + (performance.now() - started) / 1000
    return {
      follow, available: true, playing: true, state: 'playing',
      time, duration: 185.5, speed: 1, previewTime: time,
      scanRevision: revision, trackRevision: 2, renderFrameActive: true, canCreate: true,
      markers, actorLighting, keyboard, selectedId, keyboardRevision, gain, rigDistance, sceneOverride, ambientDim,
    }
  }

  function handle(message) {
    const params = message.params || {}
    switch (message.method) {
      case 'lighting.state': return reply(message.id, state())
      case 'lighting.lights': return reply(message.id, { revision, lights })
      case 'lighting.scan': revision += 1; return reply(message.id, { ok: true })
      case 'lighting.tracks.get': return reply(message.id, { follow, tracks })
      case 'lighting.tracks.set':
        follow = Boolean(params.follow)
        tracks = (params.tracks || []).map((track) => ({ ...track }))
        return reply(message.id, { ok: true, trackRevision: 2 })
      case 'lighting.preview': return reply(message.id, { ok: true })
      case 'lighting.gain':
        gain = Number(params.value) || 10
        return reply(message.id, { ok: true })
      case 'lighting.ambient':
        ambientDim = Boolean(params.enabled)
        return reply(message.id, { ok: true })
      case 'lighting.sceneLights':
        sceneOverride = Boolean(params.enabled)
        return reply(message.id, { ok: true, changed: sceneOverride ? lights.length : 0 })
      case 'lighting.rig':
        rigMode = params.mode || 'auto'
        rigDistance = Number(params.distance) || rigDistance
        return reply(message.id, { ok: true, moved: 8 })
      case 'lighting.keyboard':
        keyboard = Boolean(params.enabled)
        return reply(message.id, { ok: true })
      case 'lighting.select':
        selectedId = Number(params.id) || 0
        return reply(message.id, { ok: true })
      case 'lighting.markers':
        markers = Boolean(params.enabled)
        return reply(message.id, { ok: true })
      case 'lighting.actor':
        actorLighting = {
          found: true,
          enabled: Boolean(params.enabled),
          additive: Number(params.additive) || 1,
          status: params.enabled ? '已接管人物附加光' : '已恢复原生人物打光',
        }
        return reply(message.id, { ok: true })
      case 'lighting.camera':
        return reply(message.id, { found: true, pos: [0, 4, -12], rot: [8, 0, 0], fov: 38 })
      case 'lighting.create': {
        createdSerial += 1
        const name = 'GakuLTM Light ' + String(createdSerial).padStart(2, '0')
        lights.push({
          id: 900 + createdSerial, created: true, name,
          path: name, type: params.kind === 'point' ? 2 : 0, enabled: true, active: true,
          intensity: Number(params.intensity) || 3, range: Number(params.range) || 16,
          angle: Number(params.angle) || 45, color: params.color || [1, 0.9, 0.75],
          pos: Array.isArray(params.position) ? params.position.slice(0, 3) : [0, 0.5, -6],
          rot: Array.isArray(params.rotation) ? params.rotation.slice(0, 3) : [55, 0, 0],
        })
        revision += 1
        return reply(message.id, { ok: true, name })
      }
      case 'lighting.delete': {
        const index = lights.findIndex((light) => light.id === params.id)
        if (index >= 0) lights.splice(index, 1)
        tracks = tracks.filter((track) => track.id !== params.id)
        revision += 1
        return reply(message.id, { ok: true })
      }
      case 'lighting.move': {
        const light = lights.find((item) => item.id === params.id)
        if (light && Array.isArray(params.pos)) light.pos = params.pos
        if (light && Array.isArray(params.rot)) light.rot = params.rot
        return reply(message.id, { ok: true })
      }
      case 'lighting.reset':
        tracks = []; follow = false
        return reply(message.id, { ok: true })
      case 'lighting.presets': return reply(message.id, { items: presets })
      case 'lighting.preset.save':
        if (!presets.some((item) => item.name === params.name)) presets.push({ name: params.name, size: 0 })
        return reply(message.id, { ok: true, name: params.name })
      case 'lighting.preset.load': return reply(message.id, { ok: true, follow: true, trackRevision: 2 })
      case 'lighting.preset.delete':
        presets = presets.filter((item) => item.name !== params.name)
        return reply(message.id, { ok: true })
      default: return fail(message.id, 'unknown method ' + message.method)
    }
  }

  window.__gakultmMock = {
    state: () => ({ markers, keyboard, selectedId, keyboardRevision, gain, rigDistance, rigMode, sceneOverride, ambientDim }),
    nudgeSelected: (dx) => {
      const track = tracks.find((item) => item.id === selectedId)
      if (!track || track.keys.length === 0) return false
      track.keys[0].pos[0] += dx
      keyboardRevision += 1
      return true
    },
  }

  window.chrome = window.chrome || {}
  window.chrome.webview = {
    addEventListener(type, listener) { if (type === 'message') listeners.push(listener) },
    removeEventListener(type, listener) {
      const index = listeners.indexOf(listener)
      if (index >= 0) listeners.splice(index, 1)
    },
    postMessage(message) { setTimeout(() => handle(message), 2) },
  }
})()
