'use strict'

// ---------------------------------------------------------------- bridge
const pending = new Map()
let nextRequestId = 1
let bridgeAvailable = Boolean(window.chrome && window.chrome.webview)

function request(method, params) {
  return new Promise((resolve, reject) => {
    if (!bridgeAvailable) {
      reject(new Error('WebView2 桥不可用'))
      return
    }
    const id = nextRequestId++
    const timer = setTimeout(() => {
      if (!pending.has(id)) return
      pending.delete(id)
      reject(new Error('请求超时：' + method))
    }, 10000)
    pending.set(id, {
      resolve: (value) => { clearTimeout(timer); resolve(value) },
      reject: (error) => { clearTimeout(timer); reject(error) },
    })
    window.chrome.webview.postMessage({ v: 1, id, type: 'request', method, params: params || {} })
  })
}

if (bridgeAvailable) {
  window.chrome.webview.addEventListener('message', (event) => {
    const message = event.data
    if (!message || message.v !== 1) return
    if (message.type !== 'response') return
    const entry = pending.get(message.id)
    if (!entry) return
    pending.delete(message.id)
    if (message.ok) entry.resolve(message.result || {})
    else entry.reject(new Error((message.error && message.error.message) || '请求失败'))
  })
}

// ------------------------------------------------------------------ state
const state = {
  lights: [],
  scanRevision: -1,
  tracks: [],
  follow: false,
  transport: { available: false, playing: false, state: 'unavailable', time: 0, duration: 0, speed: 1 },
  transportAt: performance.now(),
  previewTime: 0,
  selectedTrackId: null,
  selectedKey: null,
  pxPerSec: 48,
  scrollT: 0,
  pushTimer: null,
  dragging: null,
  lastLightsAt: 0,
  canCreate: false,
  markers: false,
  actor: { found: false, enabled: false, additive: 1, multi: false, actorCount: 0, riggedActors: 0, multiStatus: '', status: '' },
  actorRigs: [],
  actorRigRefreshAt: 0,
  actorRigKey: null,
  actorRigInputs: new Map(),
  actorRigTitles: new Map(),
  timelineFrame: 0,
  tracksStale: false,
  trackEditRevision: 0,
  tracksRefreshing: false,
  pendingTrackWrites: 0,
  syncedTrackEditRevision: 0,
  trackOperation: false,
  stageTracksStale: false,
  stageTrackRevision: 0,
  stageSceneChanged: false,
  keyboard: false,
  keyboardRevision: 0,
  sentSelection: null,
  stage: { fixtures: [] },
  stageAction: null,
  stageActionRevision: 0,
  stagePolling: false,
  stageDisconnected: false,
  stageRowsKey: '',
  pendingTrackPush: Promise.resolve(),
}

const TYPE_LABEL = { 0: '聚光', 1: '平行', 2: '点光', 3: '面光' }
const TYPE_CLASS = { 0: 'spot', 1: 'dir', 2: 'point', 3: 'area' }

// ----------------------------------------------------------------- helpers
function h(tag, props, ...children) {
  const node = document.createElement(tag)
  if (props) {
    for (const [key, value] of Object.entries(props)) {
      if (value === undefined || value === null) continue
      if (key === 'class') node.className = value
      else if (key === 'text') node.textContent = value
      else if (key === 'checked') node.checked = Boolean(value)
      else if (key === 'value') node.value = value
      else if (key === 'disabled') node.disabled = Boolean(value)
      else if (key.startsWith('on') && typeof value === 'function') node.addEventListener(key.slice(2).toLowerCase(), value)
      else node.setAttribute(key, value)
    }
  }
  for (const child of children) {
    if (child === null || child === undefined || child === false) continue
    node.append(child instanceof Node ? child : document.createTextNode(String(child)))
  }
  return node
}

function clamp(value, min, max) { return Math.min(max, Math.max(min, value)) }

function sleep(ms) { return new Promise((resolve) => setTimeout(resolve, ms)) }

function formatTime(seconds) {
  const value = Math.max(0, Number(seconds) || 0)
  const minutes = Math.floor(value / 60)
  const rest = value - minutes * 60
  return String(minutes).padStart(2, '0') + ':' + rest.toFixed(3).padStart(6, '0')
}

function toast(message) {
  const node = document.getElementById('toast')
  node.textContent = message
  node.classList.remove('hidden')
  clearTimeout(toast.timer)
  toast.timer = setTimeout(() => node.classList.add('hidden'), 2200)
}

function timelineDuration() {
  let maxKey = 0
  for (const track of state.tracks) for (const key of track.keys) maxKey = Math.max(maxKey, key.t)
  const duration = state.transport.available && state.transport.duration > 0 ? state.transport.duration : 0
  return Math.max(30, duration, maxKey + 6)
}

function liveTime() {
  const transport = state.transport
  if (transport.available && transport.playing) {
    const elapsed = (performance.now() - state.transportAt) / 1000
    const time = transport.time + elapsed * (transport.speed || 1)
    const limit = transport.duration > 0 ? transport.duration : Number.POSITIVE_INFINITY
    return clamp(time, 0, limit)
  }
  return state.previewTime
}

function resolvedSignature() {
  return state.tracks.map((track) => (lightById(track.id) ? '1' : '0')).join('')
}

function readTracks(result) {
  return (result.tracks || []).map((track) => ({
    id: track.id,
    name: track.name,
    path: track.path || '',
    stageOwned: Boolean(track.stageOwned),
    enabled: track.enabled !== false,
    resolved: Boolean(track.resolved),
    bindNote: track.bindNote || '',
    color: track.color || [1, 1, 1],
    intensity: track.intensity ?? 1,
    range: track.range ?? 10,
    angle: track.angle ?? 45,
    keys: (track.keys || []).map((key) => ({
      t: key.t, enabled: key.en ?? true,
      pos: (key.pos || [0, 0, 0]).slice(0, 3),
      rot: (key.rot || [0, 0, 0]).slice(0, 3),
      hasPosition: Array.isArray(key.pos),
      hasRotation: Array.isArray(key.rot),
      color: (key.color || track.color || [1, 1, 1]).slice(0, 3),
      intensity: typeof key.int === 'number' ? key.int : -1,
      range: Number.isFinite(key.range) ? key.range : undefined,
      angle: Number.isFinite(key.angle) ? key.angle : undefined,
    })),
  }))
}

function editingTrackField() {
  return document.activeElement?.matches('#track-list input, #key-editor input, #move-strip input')
}

function hasLocalTrackEdits() {
  return state.trackEditRevision !== state.syncedTrackEditRevision
}

function applyTracks(result) {
  const previousKey = state.selectedKey
  state.tracks = readTracks(result)
  state.follow = Boolean(result.follow)
  document.getElementById('follow').checked = state.follow
  if (!selectedTrack()) state.selectedTrackId = null
  state.selectedKey = previousKey ? selectedTrack()?.keys.find((key) => key.t === previousKey.t) || null : null
  renderTracks()
  renderLights()
}

async function refreshTracksFromNative() {
  if (!state.tracksStale || state.tracksRefreshing || state.stageTracksStale || state.stageAction || state.trackOperation ||
      state.dragging || editingTrackField() || hasLocalTrackEdits() || state.pendingTrackWrites) return
  const revision = state.trackEditRevision
  const stageRevision = state.stageTrackRevision
  state.tracksRefreshing = true
  try {
    const result = await request('lighting.tracks.get')
    if (revision !== state.trackEditRevision || stageRevision !== state.stageTrackRevision || state.stageTracksStale ||
        state.stageAction || state.trackOperation || state.dragging || editingTrackField()) return
    state.tracksStale = false
    applyTracks(result)
  } catch (error) {
    state.tracksStale = true
  } finally {
    state.tracksRefreshing = false
  }
}

function trackById(id) {
  return state.tracks.find((track) => track.id === id) || null
}

function lightById(id) {
  const light = state.lights.find((item) => item.id === id)
  const fixture = stageFixture(id)
  return fixture ? { ...light, ...fixture } : light || null
}

function keyPose(track, key, property) {
  const hasPose = property === 'pos' ? key.hasPosition : key.hasRotation
  return hasPose === false ? lightById(track.id)?.[property] : key[property]
}

function serializeTracks() {
  return state.tracks.map((track) => ({
    id: track.id,
    name: track.name,
    path: track.path,
    ...(track.stageOwned ? { stageOwned: true } : {}),
    enabled: track.enabled !== false,
    color: track.color.slice(),
    intensity: track.intensity,
    range: track.range,
    angle: track.angle,
    keys: track.keys
      .slice()
      .sort((a, b) => a.t - b.t)
      .map((key) => {
        const out = { t: key.t, en: key.enabled, color: key.color?.slice(), int: key.intensity }
        if (key.hasPosition !== false) out.pos = key.pos.slice()
        if (key.hasRotation !== false) out.rot = key.rot.slice()
        if (Number.isFinite(key.range)) out.range = key.range
        if (Number.isFinite(key.angle)) out.angle = key.angle
        return out
      }),
  }))
}

// -------------------------------------------------------------- transport
async function pollState() {
  try {
    const result = await request('lighting.state', {})
    const label = document.querySelector('.brand-sub')
    const versionLabel = result.version ? 'v' + result.version : '灯光台'
    if (label && label.textContent !== versionLabel) label.textContent = versionLabel
    applyTransport(result)
    if (result.actorLighting?.multi && performance.now() - state.actorRigRefreshAt > 900) {
      state.actorRigRefreshAt = performance.now()
      const rigs = await request('lighting.actorRigState', {}).catch(() => null)
      if (rigs?.available) {
        state.actorRigs = rigs.actors || []
        renderActorRigControls()
      }
    } else if (!result.actorLighting?.multi && state.actorRigs.length) {
      // Multi lighting was turned off: drop stale rows instead of leaving them editable.
      state.actorRigs = []
      renderActorRigControls()
    }
  } catch (error) {
    setMotionPill('off', '灯光台未连接')
  }
}

function applyTransport(result) {
  state.transport = {
    available: Boolean(result.available),
    playing: Boolean(result.playing),
    state: result.state || 'unavailable',
    time: Number(result.time) || 0,
    duration: Number(result.duration) || 0,
    speed: Number(result.speed) || 1,
  }
  state.transportAt = performance.now()
  state.canCreate = Boolean(result.canCreate)
  document.getElementById('btn-create').disabled = !state.canCreate
  const markerBox = document.getElementById('show-markers')
  if (performance.now() - (state.markersTouchedAt || 0) > 1200) {
    state.markers = Boolean(result.markers)
    markerBox.checked = state.markers
  } else {
    state.markers = markerBox.checked
  }
  state.keyboard = Boolean(result.keyboard)
  document.getElementById('keyboard-toggle').checked = state.keyboard
  if (typeof result.gain === 'number' && document.activeElement !== document.getElementById('gain')) {
    document.getElementById('gain').value = String(Math.round(result.gain * 100) / 100)
  }
  if (typeof result.lightLimit === 'number' && document.activeElement !== document.getElementById('light-limit')) {
    document.getElementById('light-limit').value = String(result.lightLimit)
  }
  if (typeof result.ambientDim === 'boolean' && document.activeElement !== document.getElementById('ambient-dim')) {
    document.getElementById('ambient-dim').checked = result.ambientDim
  }
  if (typeof result.sceneOverride === 'boolean' && document.activeElement !== document.getElementById('scene-lights')) {
    document.getElementById('scene-lights').checked = result.sceneOverride
  }
  if (typeof result.rigDistance === 'number' && document.activeElement !== document.getElementById('rig-distance')) {
    document.getElementById('rig-distance').value = String(Math.round(result.rigDistance * 10) / 10)
  }
  if (typeof result.keyboardRevision === 'number' && result.keyboardRevision !== state.keyboardRevision) {
    state.keyboardRevision = result.keyboardRevision
    state.tracksStale = true
    refreshTracksFromNative()
  }
  state.actor = result.actorLighting || state.actor
  renderActorStatus()
  if (!state.stageAction && !state.trackOperation && !hasLocalTrackEdits() && !state.pendingTrackWrites) state.follow = Boolean(result.follow)
  const followInput = document.getElementById('follow')
  if (followInput.checked !== state.follow) followInput.checked = state.follow
  if (!state.transport.playing) state.previewTime = Number(result.previewTime ?? result.time) || 0

  const clock = result.clockSource === 'gakustage' ||
    (result.clockSource !== 'gakumotion' && state.stage.stageClock) ? 'GakuStage' : 'GakuMotion'
  if (result.clockSource === 'off') setMotionPill('off', '灯光跟随已关闭')
  else if (result.clockSource === 'preview') setMotionPill('on', '灯光手动预览')
  else if (result.clockSource === 'held') setMotionPill('off', clock + ' 断开，保持灯光')
  else if (!state.transport.available) setMotionPill('off', '等待 ' + clock + ' 时钟')
  else if (state.transport.playing) setMotionPill('play', clock + ' 播放中')
  else if (state.transport.state === 'paused') setMotionPill('on', clock + ' 已暂停')
  else setMotionPill('on', clock + ' 已连接 · 待机')
}

function setMotionPill(kind, text) {
  const pill = document.getElementById('motion-pill')
  pill.className = 'pill ' + (kind === 'play' ? 'pill-play' : kind === 'on' ? 'pill-on' : 'pill-off')
  pill.textContent = text
}

// ----------------------------------------------------------- native stage light
const STAGE_FIXTURE_PATH = 'RealLight/Real Ligh_Actor/Spot Light_LightShaft'

function stageFixture(id) {
  return state.stage.fixtures.find((fixture) => fixture.id === id)
}

function isStageNative(light) {
  return light.stageNative || light.path === STAGE_FIXTURE_PATH || Boolean(stageFixture(light.id)) ||
    (state.stage.stock && !light.created && [0, 2].includes(light.type) && light.path?.startsWith('RealLight/'))
}

function renderStageLight() {
  const stage = state.stage
  const status = document.getElementById('stage-light-status')
  const labels = {
    waiting: '等待 GakuStage 挂载舞台',
    loading: '正在加载舞台与原生时间轴…',
    failed: '舞台加载失败，请在 GakuStage 查看状态',
    unsupported: '当前舞台没有可接管的灯具',
    service_unavailable: '当前 GakuStage 版本不提供灯具接管',
    timeline_unavailable: '原生时间轴未就绪，请在 GakuStage 查看状态',
    native_active: 'Stage 正在驱动灯光，请先暂停 Stage 灯轨',
    groups_off: '请检查 Stage 的局部光、光束组及保留摄影光设置',
    ambiguous: '找到多个原生灯光场景，请卸载多余舞台后重新扫描',
    scan_required: '等待扫描 RealLight，若未找到灯具请在舞台加载完后重新扫描',
    scanning: '正在识别舞台灯具…',
    ready: stage.fixtures.length + ' 盏可交接灯具',
  }
  const text = state.stageDisconnected ? '无法读取舞台灯状态' : labels[stage.status] || labels.waiting
  const pending = Boolean(state.switchingStage || stage.switching)
  const clock = document.getElementById('clock-source')
  if (!state.switchingStage) clock.value = stage.stageClock ? 'stage' : 'motion'
  const pause = document.getElementById('stage-yield')
  const resume = document.getElementById('stage-return')
  pause.hidden = !stage.stock || stage.status !== 'native_active'
  resume.hidden = !stage.stock || !stage.changed
  const hint = stage.status === 'native_active'
    ? '暂停会影响整个舞台的灯光、设备和投影轨。释放全部后可恢复。'
    : stage.changed ? '退出或换舞台前，请先释放全部，再恢复 Stage 灯轨。' : ''
  const pivot = stage.moving ? '实体转轴绑定 ' + stage.heads + '/' + stage.moving + (stage.heads ? '' : ' · 请检查日志中的 [LTM] pivot') : ''
  const message = [pivot, stage.notice, hint].filter(Boolean).join(' · ')
  if (status.textContent !== message) status.textContent = message

  const fixtures = stage.status === 'ready' ? stage.fixtures : []
  const disabled = Boolean(pending || state.stageDisconnected || state.stageAction || state.trackOperation || state.stageTracksStale)
  const leasedCount = fixtures.filter((fixture) => fixture.leased).length
  const summary = document.getElementById('stage-summary')
  if (summary) {
    summary.textContent = state.stageBulkProgress ||
      (stage.stage || '未挂载舞台') + ' · ' + text +
      (stage.status === 'ready' ? ' · 已接管 ' + leasedCount + '/' + fixtures.length : '')
  }
  const bulk = Boolean(state.stageBulk)
  clock.disabled = disabled || bulk
  pause.disabled = resume.disabled = disabled || bulk || leasedCount > 0
  const takeAll = document.getElementById('stage-takeover-all')
  if (takeAll) takeAll.disabled = disabled || bulk || stage.status !== 'ready' || !fixtures.some((fixture) => !fixture.leased)
  const releaseAll = document.getElementById('stage-release-all')
  if (releaseAll) releaseAll.disabled = disabled || bulk || stage.status !== 'ready' || !fixtures.some((fixture) => fixture.leased)
  const rowsKey = JSON.stringify([stage.scene, disabled, bulk, state.stageAction?.id,
    fixtures.map(({ id, name, path, beam, leased }) => [id, name, path, beam, leased])])
  if (rowsKey === state.stageRowsKey) return
  state.stageRowsKey = rowsKey
  document.getElementById('stage-fixtures').replaceChildren(...fixtures.map((fixture) => {
    const { id, name, path, beam, leased } = fixture
    const label = leased ? '释放' : '接管'
    const pending = state.stageAction?.id === id && state.stageAction.scene === stage.scene
    return h('div', { class: 'light-row' + (leased ? ' selected' : '') },
      h('div', { class: 'light-main' },
        h('div', { class: 'light-name', text: name, title: name }),
        h('div', { class: 'light-path', text: path, title: path }),
        h('div', { class: leased ? 'light-added' : 'light-path', role: 'status',
          text: (pending ? '正在交接…' : leased ? 'LTM 接管中' : stage.stock ? '等待接管' : '原生轨道控制') + (beam ? ' · VLB' : '') })),
      h('button', { class: 'btn light-add', type: 'button', text: label, disabled,
        'aria-label': label + ' ' + name, onclick: () => changeStageLight(id, leased) }))
  }))
}

function applyStage(stage) {
  const previous = state.stage
  const fixtures = Array.isArray(stage.fixtures) ? stage.fixtures : []
  const leasedIds = (items) => items.filter((fixture) => fixture.leased).map((fixture) => fixture.id).sort().join(',')
  const sceneChanged = stage.scene !== previous.scene || stage.stage !== previous.stage
  const leasesChanged = leasedIds(fixtures) !== leasedIds(previous.fixtures)
  if (sceneChanged || leasesChanged) {
    state.stageTrackRevision += 1
    state.stageTracksStale = true
    if (sceneChanged) state.stageSceneChanged = true
  }
  state.stage = { ...stage, fixtures }
  state.stageDisconnected = false
  if (sceneChanged || stage.stock !== previous.stock || fixtures.map((fixture) => fixture.id).join(',') !== previous.fixtures.map((fixture) => fixture.id).join(',')) renderLights()
  renderStageLight()
}

async function syncStageTracks() {
  if (!state.stageTracksStale || state.trackOperation || state.dragging || editingTrackField()) return
  const revision = state.stageTrackRevision
  await state.pendingTrackPush
  const result = await request('lighting.tracks.get')
  if (revision !== state.stageTrackRevision || state.trackOperation || state.dragging || editingTrackField()) return
  const owned = new Map(readTracks(result).filter((track) => track.stageOwned && stageFixture(track.id)?.leased)
    .map((track) => [track.id, track]))
  state.tracks = state.tracks.filter((track) => {
    if (!track.stageOwned) return !stageFixture(track.id)
    if (state.stageSceneChanged || !owned.has(track.id)) return false
    owned.delete(track.id)
    return true
  }).concat([...owned.values()])
  state.stageTracksStale = false
  state.stageSceneChanged = false
  if (!hasLocalTrackEdits()) {
    state.follow = Boolean(result.follow)
    document.getElementById('follow').checked = state.follow
  }
  if (!selectedTrack()) state.selectedTrackId = null
  if (!selectedTrack()?.keys.includes(state.selectedKey)) state.selectedKey = null
  renderTracks()
  renderLights()
  if (hasLocalTrackEdits()) queueTrackPush()
}

async function pollStageLight() {
  if (state.stagePolling || state.stageAction) return
  state.stagePolling = true
  const actionRevision = state.stageActionRevision
  try {
    const stage = await request('lighting.stage.state')
    if (actionRevision === state.stageActionRevision) applyStage(stage)
  } catch (error) {
    if (actionRevision === state.stageActionRevision) state.stageDisconnected = true
  }
  try {
    if (!state.stageAction && !state.stageDisconnected) await syncStageTracks()
  } catch (error) {
    // Keep the last fixture snapshot and retry the track read on the next poll.
  } finally {
    state.stagePolling = false
    renderStageLight()
  }
  await refreshTracksFromNative()
}

async function changeStageLight(id, release) {
  const { scene, status } = state.stage
  const fixture = stageFixture(id)
  if (state.stageAction || state.trackOperation || state.stageTracksStale || state.dragging || state.stageDisconnected ||
      status !== 'ready' || !scene || !fixture || fixture.leased !== release) return
  state.stageActionRevision += 1
  state.stageAction = { id, scene }
  setTrackControlsLocked(true)
  try {
    await flushTrackEdits()
    const action = await request(release ? 'lighting.stage.release' : 'lighting.stage.takeover', { id, scene })
    if (!Number.isFinite(action.commandRevision)) throw new Error('未收到舞台命令编号')
    const deadline = performance.now() + 7000
    do {
      applyStage(await request('lighting.stage.state'))
      if (state.stage.scene !== scene) throw new Error('舞台已切换，请重新选择灯具')
      if (state.stage.commandRevision >= action.commandRevision) break
      await sleep(100)
    } while (performance.now() < deadline)
    if (!(state.stage.commandRevision >= action.commandRevision)) throw new Error('等待舞台响应超时')
    if (state.stage.commandRevision === action.commandRevision && state.stage.commandError) throw new Error(state.stage.commandError)
    if (stageFixture(id)?.leased !== !release) throw new Error('灯具接管状态已变化，请重试')
    await syncStageTracks()
    if (!release) {
      const track = trackById(id)
      if (!track) throw new Error('舞台灯已接管，正在等待灯组同步')
      state.selectedTrackId = id
      state.selectedKey = track.keys[0] || null
    }
    toast(fixture.name + (release ? ' 已释放' : ' 已接管，可编辑关键帧'))
  } catch (error) {
    toast(error.message)
  } finally {
    state.stageAction = null
    setTrackControlsLocked(false)
    renderTracks()
    pollStageLight()
  }
}

function requireStage(stage, expected) {
  if (stage.status === 'native_active') throw new Error('请先在「舞台」页暂停 Stage 灯轨')
  if (stage.switching) throw new Error('正在切换灯轨，请等待舞台确认')
  if (stage.status !== 'ready' || !stage.scene) throw new Error('请先挂载舞台并等待原生灯就绪')
  if (expected && (stage.scene !== expected.scene || stage.stage !== expected.stage)) {
    throw new Error('舞台已切换，操作已停止')
  }
  return stage
}

function matchRigTracks(data, stage) {
  const source = data?.state ?? data
  if (!Array.isArray(source?.tracks) || !source.tracks.length) {
    throw new Error('JSON 中没有可用的灯光轨道')
  }
  const mismatch = [data.stage, source.stage].find((id) => id && id !== stage.stage)
  if (mismatch) {
    throw new Error('请先挂载 JSON 对应的舞台 ' + mismatch)
  }
  if (source.tracks.length > 256) throw new Error('灯光轨道不能超过 256 条')
  const matched = []
  const used = new Set()
  const paths = new Map(), names = new Map()
  for (const fixture of stage.fixtures) {
    for (const [map, value] of [[paths, fixture.path], [names, fixture.name]]) {
      if (value) map.set(value, map.has(value) ? null : fixture)
    }
  }
  for (const track of source.tracks) {
    if (!track || typeof track !== 'object') throw new Error('JSON 灯光轨道格式无效')
    const fixture = track.path ? paths.get(track.path) : names.get(track.name)
    if (!fixture) {
      throw new Error((fixture === null ? '灯具路径重复 ' : '当前舞台缺少灯具 ') + (track.path || track.name || track.id))
    }
    if (used.has(fixture.id)) throw new Error('JSON 重复引用灯具 ' + fixture.path)
    used.add(fixture.id)
    if (!Array.isArray(track.keys) || track.keys.length > 4096) {
      throw new Error('关键帧格式无效或数量超限 ' + fixture.path)
    }
    for (const key of track.keys) {
      if (!key || typeof key.t !== 'number' || !Number.isFinite(key.t) || key.t < 0) {
        throw new Error('关键帧时间无效 ' + fixture.path)
      }
    }
    matched.push({...track, id: fixture.id, name: fixture.name, path: fixture.path, stageOwned: true})
  }
  return {tracks: matched, follow: source.follow ?? true}
}

async function stageCommand(id, scene, release) {
  state.stageActionRevision += 1
  const action = await request(release ? 'lighting.stage.release' : 'lighting.stage.takeover', {id, scene})
  if (!Number.isFinite(action.commandRevision)) throw new Error('未收到灯具命令编号')
  const deadline = performance.now() + 8000
  do {
    const stage = await request('lighting.stage.state')
    if (stage.status !== 'ready' || stage.scene !== scene) throw new Error('舞台已切换')
    if (stage.commandRevision >= action.commandRevision) {
      if (stage.commandRevision === action.commandRevision && stage.commandError) throw new Error(stage.commandError)
      const fixture = stage.fixtures.find((item) => item.id === id)
      if (!fixture || fixture.leased !== !release) throw new Error('灯具接管状态未确认 ' + id)
      if (!state.stageBulk) applyStage(stage)
      return stage
    }
    await sleep(40)
  } while (performance.now() < deadline)
  throw new Error('等待灯具响应超时')
}

async function executeStageBatch(title, operation) {
  if (state.stageBulk || state.stageAction || state.trackOperation) throw new Error('上一操作仍在执行')
  state.stageBulk = true
  state.stageBulkProgress = title
  setTrackControlsLocked(true)
  renderStageLight()
  try {
    await flushTrackEdits()
    return await operation(requireStage(await request('lighting.stage.state')))
  } finally {
    state.stageBulk = false
    state.stageBulkProgress = ''
    state.stageAction = null
    setTrackControlsLocked(false)
    renderStageLight()
    pollStageLight()
  }
}

async function stageBatchChange(stage, targets, release, attempted = []) {
  let current = stage
  for (const [index, id] of targets.entries()) {
    const fixture = current.fixtures.find((item) => item.id === id)
    if (!fixture || current.scene !== stage.scene) throw new Error('灯具已变化 ' + id)
    if (fixture.leased === !release) continue
    state.stageAction = {id, scene: stage.scene}
    state.stageBulkProgress = (release ? '正在释放 ' : '正在接管 ') + (index + 1) + '/' + targets.length
    if (index % 4 === 0 || index + 1 === targets.length) renderStageLight()
    attempted.push(id)
    current = await stageCommand(id, stage.scene, release)
  }
  return current
}

async function rollbackStageBatch(stage, ids) {
  if (!ids.length) return
  const latest = await request('lighting.stage.state')
  if (latest.status !== 'ready' || latest.scene !== stage.scene || latest.stage !== stage.stage) return
  let current = latest
  const unresolved = []
  for (const id of [...ids].reverse()) {
    try {
      current = await stageBatchChange(current, [id], true)
    } catch (error) {
      unresolved.push(id)
    }
  }
  if (unresolved.length) throw new Error('未释放灯具 ' + unresolved.join(', '))
}

async function takeoverAllStage() {
  try {
    const message = await executeStageBatch('检查原生灯具', async (stage) => {
      const targets = stage.fixtures.filter((fixture) => !fixture.leased).map((fixture) => fixture.id)
      if (!targets.length) return '所有可交接的原生灯已接管'
      const attempted = []
      try {
        const result = await stageBatchChange(stage, targets, false, attempted)
        applyStage(result)
      } catch (error) {
        try { await rollbackStageBatch(stage, attempted) }
        catch (rollback) { throw new Error(error.message + '，' + rollback.message) }
        throw error
      }
      applyTracks(await request('lighting.tracks.get'))
      renderTracks()
      return '已接管 ' + targets.length + ' 盏原生灯'
    })
    toast(message)
  } catch (error) { toast('接管中断 ' + error.message) }
}

async function releaseAllStage() {
  try {
    const message = await executeStageBatch('检查已接管灯具', async (stage) => {
      const targets = stage.fixtures.filter((fixture) => fixture.leased).map((fixture) => fixture.id)
      if (!targets.length) return '当前没有接管的原生灯'
      const result = await stageBatchChange(stage, targets, true)
      applyStage(result)
      applyTracks(await request('lighting.tracks.get'))
      renderTracks()
      return '已释放 ' + targets.length + ' 盏原生灯'
    })
    toast(message)
  } catch (error) { toast('释放中断，请刷新核对剩余接管数 ' + error.message) }
}

async function importRigData(data) {
  return executeStageBatch('检查 JSON 和当前舞台', async (stage) => {
    const imported = matchRigTracks(data, stage)
    const initial = await request('lighting.tracks.get')
    const ids = new Set(imported.tracks.map((track) => track.id))
    const retained = initial.tracks.filter((track) => !ids.has(track.id))
    if (retained.length + imported.tracks.length > 256) throw new Error('合并后的轨道超过 256 条')
    const targets = stage.fixtures.filter((fixture) => ids.has(fixture.id) && !fixture.leased).map((fixture) => fixture.id)
    const attempted = []
    try {
      await stageBatchChange(stage, targets, false, attempted)
      const ready = requireStage(await request('lighting.stage.state'), stage)
      if (ready.fixtures.filter((fixture) => fixture.leased && ids.has(fixture.id)).length !== ids.size) {
        throw new Error('文件中的灯具接管不完整')
      }
      state.stageBulkProgress = '正在写入灯光轨道'
      renderStageLight()
      await request('lighting.tracks.set', {follow: imported.follow, tracks: [...retained, ...imported.tracks]})
    } catch (error) {
      try { await rollbackStageBatch(stage, attempted) }
      catch (rollback) { throw new Error(error.message + '，' + rollback.message) }
      throw error
    }
    const actual = await request('lighting.tracks.get')
    const confirmed = new Map(actual.tracks.map((track) => [track.id, track]))
    for (const track of imported.tracks) {
      const readback = confirmed.get(track.id)
      if (!readback?.stageOwned || readback.path !== track.path || readback.keys.length !== track.keys.length) {
        throw new Error('轨道读回不一致，请刷新检查 ' + track.path)
      }
    }
    state.stageTracksStale = false
    state.stageSceneChanged = false
    applyTracks(actual)
    renderTracks()
    renderLights()
    showPane('arrange')
    return '已应用 ' + imported.tracks.length + ' 条轨道，新接管 ' + targets.length + ' 盏灯'
  })
}

async function openImportDialog() {
  document.getElementById('import-status').textContent = ''
  document.getElementById('import-backdrop').classList.remove('hidden')
  document.getElementById('import-path').focus()
  try {
    applyStage(await request('lighting.stage.state'))
  } catch (error) {
    document.getElementById('import-status').textContent = '无法读取舞台状态：' + error.message
  }
}

function closeImportDialog() {
  document.getElementById('import-backdrop').classList.add('hidden')
}

async function confirmImport() {
  const path = document.getElementById('import-path').value.trim()
  const status = document.getElementById('import-status')
  const button = document.getElementById('import-confirm')
  if (!path) {
    status.textContent = '请填写 JSON 文件路径'
    return
  }
  button.disabled = true
  status.textContent = '读取中…'
  try {
    applyStage(await request('lighting.stage.state'))
    const file = await request('lighting.file.read', { path })
    let data
    try {
      data = JSON.parse(file.text)
    } catch (error) {
      throw new Error('JSON 解析失败：' + error.message)
    }
    status.textContent = '导入中…'
    const message = await importRigData(data)
    status.textContent = message
    toast(message)
    closeImportDialog()
  } catch (error) {
    status.textContent = error.message
    toast('导入失败：' + error.message)
  } finally {
    button.disabled = false
  }
}

// ----------------------------------------------------------------- lights
async function pollLights() {
  try {
    const result = await request('lighting.lights', {})
    const lights = Array.isArray(result.lights) ? result.lights : []
    if (result.revision !== state.scanRevision) {
      state.scanRevision = result.revision
      state.lights = lights
      state.lightsTotal = result.total || lights.length
      state.lightsTruncated = Boolean(result.truncated)
      renderLights()
      const signature = resolvedSignature()
      if (signature !== state.resolvedSignature || state.tracks.some((track) => !track.resolved)) {
        state.resolvedSignature = signature
        state.tracksStale = true
      }
    }
    document.getElementById('scan-note').textContent =
      lights.length > 0
        ? '扫描到 ' + lights.length + ' 盏灯——括号内为层级路径（如需刷新请点「重新扫描」）'
        : (state.scanRevision ? '当前场景没有检测到 UnityEngine.Light' : '尚未扫描：请点顶部「重新扫描」获取灯光列表')
  } catch (error) {
    document.getElementById('scan-note').textContent = '无法读取灯光列表：' + error.message
  }
}

function renderLights() {
  const list = document.getElementById('light-list')
  const needle = document.getElementById('search').value.trim().toLowerCase()
  list.replaceChildren()
  const MAX_ROWS = 100
  let shown = 0
  for (const light of state.lights) {
    if (shown >= MAX_ROWS) break
    if (isStageNative(light)) continue
    const haystack = (light.name + ' ' + light.path).toLowerCase()
    if (needle && !haystack.includes(needle)) continue
    shown += 1
    const tracked = state.tracks.some((track) => track.id === light.id)
    const type = TYPE_LABEL[light.type] || ('类型' + light.type)
    const row = h('div', { class: 'light-row' + (tracked ? ' selected' : '') },
      h('span', { class: 'light-type ' + (TYPE_CLASS[light.type] || ''), text: type }),
      h('div', { class: 'light-main' },
        h('div', { class: 'light-name' },
          light.name,
          light.created ? h('span', { class: 'light-created', text: '自建' }) : null),
        h('div', { class: 'light-path', text: light.path || '（无路径）' })),
      tracked
        ? h('span', { class: 'light-added', text: '已加入' })
        : h('button', {
          class: 'btn light-add',
          text: '加入',
          onclick: (event) => { event.stopPropagation(); addTrack(light) },
        }))
    list.append(row)
  }
  if (shown === 0) list.append(h('div', { class: 'preset-empty', text: state.lights.length ? '没有匹配的灯光' : '等待扫描…' }))
  if (state.lights.length > MAX_ROWS && !needle) {
    list.append(h('div', { class: 'side-foot', text: '仅显示前 ' + MAX_ROWS + ' 盏，输入搜索可过滤（共 ' + state.lights.length + '）' }))
  }
  document.getElementById('light-count').textContent =
    state.lightsTruncated ? (state.lights.length + '/' + (state.lightsTotal || state.lights.length)) : String(state.lights.length)
}

// ----------------------------------------------------------------- tracks
function addTrack(light) {
  if (state.stageAction || state.trackOperation || isStageNative(light)) return
  if (state.tracks.some((track) => track.id === light.id)) {
    toast('这盏灯已经在灯组里')
    return
  }
  const start = liveTime()
  const track = {
    id: light.id,
    name: light.name,
    path: light.path,
    color: (light.color || [1, 1, 1]).slice(0, 3),
    intensity: typeof light.intensity === 'number' ? light.intensity : 1,
    range: typeof light.range === 'number' ? light.range : 10,
    angle: typeof light.angle === 'number' ? light.angle : 45,
    keys: [{ t: start, enabled: light.enabled !== false, pos: (light.pos || [0, 0, 0]).slice(0, 3), rot: (light.rot || [0, 0, 0]).slice(0, 3) }],
  }
  state.tracks.push(track)
  state.selectedTrackId = track.id
  state.selectedKey = track.keys[0]
  renderLights()
  renderTracks()
  schedulePush()
}

function removeTrack(id) {
  state.tracks = state.tracks.filter((track) => track.id !== id)
  if (state.selectedTrackId === id) state.selectedTrackId = null
  if (state.selectedKey && !state.tracks.some((track) => track.keys.includes(state.selectedKey))) state.selectedKey = null
  renderLights()
  renderTracks()
  schedulePush()
}

function renderTracks() {
  const list = document.getElementById('track-list')
  const hint = document.getElementById('track-hint')
  list.replaceChildren()
  if (state.tracks.length === 0) {
    hint.textContent = '从左侧加入场景灯或接管原生舞台灯，然后在时间轴打关键帧'
    list.append(h('div', { class: 'preset-empty', text: '灯组为空' }))
  }
  hint.textContent = '共 ' + state.tracks.length + ' 盏灯；点击卡片切换，双击时间轴空白处可在该时间打点'
  for (const track of state.tracks) {
    const light = lightById(track.id)
    const fixture = track.stageOwned && stageFixture(track.id)
    const resolved = track.stageOwned ? Boolean(fixture?.leased) : Boolean(light || track.resolved)
    const card = h('div', {
      class: 'track-card' + (state.selectedTrackId === track.id ? ' selected' : '') + (resolved ? '' : ' unresolved'),
      onclick: () => { state.selectedTrackId = track.id; renderTracks() },
    })
    card.append(h('div', { class: 'track-title' },
      h('div', { class: 'track-name', text: track.name + (track.stageOwned ? ' · 原生舞台灯' : '') }),
      h('div', { class: 'track-sub' },
        resolved ? (track.path || '（无路径）')
          : h('span', { class: 'warn', text: track.bindNote || '场景中未找到该灯（可能已切换场景）' }))))

    const controls = h('div', { class: 'track-controls' })
    controls.append(numberField('颜色', track.color, null, (value) => { track.color = value; schedulePush() }, true))
    controls.append(rangeField('强度', track.intensity, 0, 8, 0.05, (value) => { track.intensity = value; schedulePush() }))
    controls.append(rangeField('范围', track.range, 0, 60, 0.5, (value) => { track.range = value; schedulePush() }))
    controls.append(rangeField('聚光角', track.angle, 1, 179, 1, (value) => { track.angle = value; schedulePush() }))
    card.append(controls)

    const actions = h('div', { class: 'track-actions' },
      h('div', { class: 'track-keys', text: track.keys.length + ' 个关键帧' }),
      h('button', {
        class: 'btn btn-danger', text: track.stageOwned ? '释放' : '移除',
        disabled: track.stageOwned && (!fixture?.leased || state.stageDisconnected || state.stageTracksStale),
        onclick: (event) => { event.stopPropagation(); if (track.stageOwned) changeStageLight(track.id, true); else removeTrack(track.id) },
      }))
    if (light && light.created) {
      actions.append(h('button', {
        class: 'btn btn-danger', text: '删除自建灯',
        onclick: (event) => { event.stopPropagation(); deleteCreatedLight(track) },
      }))
    }
    card.append(actions)
    list.append(card)
  }
  renderKeyEditor()
  renderMoveStrip()
  if (state.sentSelection !== state.selectedTrackId) {
    state.sentSelection = state.selectedTrackId
    request('lighting.select', { id: state.selectedTrackId || 0 }).catch(() => {})
  }
}

async function deleteCreatedLight(track) {
  try {
    await request('lighting.delete', { id: track.id })
    removeTrack(track.id)
    toast('已删除自建灯：' + track.name)
  } catch (error) {
    toast('删除失败：' + error.message)
  }
}

function numberField(label, color, onChange, commit, isColor) {
  const field = h('div', { class: 'field' }, h('span', { class: 'field-label', text: label }))
  if (isColor) {
    const value = rgbToHex(color)
    const input = h('input', { type: 'color', value })
    input.addEventListener('input', () => commit(hexToRgb(input.value)))
    field.append(input)
    return field
  }
  const input = h('input', { type: 'number', step: '0.1', value: String(color) })
  input.addEventListener('change', () => { const value = Number(input.value); if (Number.isFinite(value)) onChange(value) })
  field.append(input)
  return field
}

function rangeField(label, value, min, max, step, onChange) {
  const field = h('div', { class: 'field' }, h('span', { class: 'field-label', text: label + ' ' + Number(value).toFixed(2) }))
  const input = h('input', { type: 'range', min, max, step, value })
  input.addEventListener('input', () => {
    const next = Number(input.value)
    field.firstChild.textContent = label + ' ' + next.toFixed(2)
    onChange(next)
  })
  field.append(input)
  return field
}

function rgbToHex(color) {
  const channel = (value) => clamp(Math.round((Number(value) || 0) * 255), 0, 255).toString(16).padStart(2, '0')
  return '#' + channel(color[0]) + channel(color[1]) + channel(color[2])
}

function hexToRgb(hex) {
  const value = hex.replace('#', '')
  return [parseInt(value.slice(0, 2), 16) / 255, parseInt(value.slice(2, 4), 16) / 255, parseInt(value.slice(4, 6), 16) / 255]
}

// -------------------------------------------------------------- move strip
function selectedTrack() { return trackById(state.selectedTrackId) }

function selectedLight() {
  const track = selectedTrack()
  return track ? lightById(track.id) : null
}

async function cameraPose() {
  try {
    const result = await request('lighting.camera', {})
    return result && result.found ? result : null
  } catch (error) {
    return null
  }
}

function nearestKey(track) {
  if (track.keys.length === 0) return null
  const time = liveTime()
  let best = track.keys[0]
  for (const key of track.keys) if (Math.abs(key.t - time) < Math.abs(best.t - time)) best = key
  return best
}

function moveSelection() {
  const track = selectedTrack()
  if (!track) return null
  const selected = state.selectedKey && track.keys.includes(state.selectedKey) ? state.selectedKey : null
  const key = selected || nearestKey(track)
  const light = lightById(track.id)
  const position = key ? keyPose(track, key, 'pos') : light?.pos
  return { track, key, selected: Boolean(selected), light, position }
}

function renderMoveStrip() {
  const strip = document.getElementById('move-strip')
  const selection = moveSelection()
  if (!selection || !selection.position) {
    strip.classList.add('hidden')
    document.getElementById('move-hint').textContent = ''
    return
  }
  strip.classList.remove('hidden')
  const position = selection.position
  document.getElementById('move-x').value = Number(position[0]).toFixed(2)
  document.getElementById('move-y').value = Number(position[1]).toFixed(2)
  document.getElementById('move-z').value = Number(position[2]).toFixed(2)
  const hint = document.getElementById('move-hint')
  if (selection.key) {
    hint.textContent = selection.selected
      ? '正在移动选中的关键帧位置'
      : '将移动离播放头最近的关键帧 @ ' + formatTime(selection.key.t)
  } else hint.textContent = '直接移动场景中的灯'
}

function applyMove(nextPosition) {
  const selection = moveSelection()
  if (!selection) return
  const { track, key, light } = selection
  if (key) {
    state.selectedKey = key
    key.pos = nextPosition.slice(0, 3)
    key.hasPosition = true
    renderMoveStrip()
    renderKeyEditor()
    schedulePush()
    return
  }
  if (!light) { toast('场景中找不到该灯'); return }
  light.pos = nextPosition.slice(0, 3)
  renderMoveStrip()
  request('lighting.move', { id: track.id, pos: nextPosition }).catch((error) => toast('移动失败：' + error.message))
}

async function moveToCamera() {
  const selection = moveSelection()
  if (!selection) { toast('先选中一盏灯'); return }
  const camera = await cameraPose()
  if (state.stageAction || state.trackOperation || !state.tracks.includes(selection.track)) return
  if (!camera) { toast('找不到相机：请先用「镜头前」新建，或手动输入坐标'); return }
  const rotation = camera.rot.slice(0, 3)
  const radians = rotation.map((value) => (value * Math.PI) / 180)
  // Unity 的 Y 轴旋转：前向 = (sin(yaw)cos(pitch), -sin(pitch), cos(yaw)cos(pitch))
  const yaw = radians[1]
  const pitch = radians[0]
  const forward = [Math.sin(yaw) * Math.cos(pitch), -Math.sin(pitch), Math.cos(yaw) * Math.cos(pitch)]
  const target = [
    camera.pos[0] + forward[0] * 6,
    camera.pos[1] + forward[1] * 6,
    camera.pos[2] + forward[2] * 6,
  ]
  const { track, key } = selection
  if (key) {
    state.selectedKey = key
    key.pos = target
    key.rot = rotation
    key.hasPosition = true
    key.hasRotation = true
    renderMoveStrip()
    renderKeyEditor()
    schedulePush()
    toast('已把最近的关键帧移到视野中心')
    return
  }
  if (!selection.light) { toast('场景中找不到这盏灯'); return }
  selection.light.pos = target
  selection.light.rot = rotation
  renderMoveStrip()
  try {
    await request('lighting.move', { id: track.id, pos: target, rot: rotation })
    toast('已把灯移到视野中心')
  } catch (error) {
    toast('移动失败：' + error.message)
  }
}

function nudgeSelected(axis, direction) {
  const selection = moveSelection()
  if (!selection || !selection.position) return
  const step = Number(document.getElementById('move-step').value) || 0.5
  const delta = step * direction
  const next = selection.position.slice(0, 3)
  const index = axis === 'x' ? 0 : axis === 'y' ? 1 : 2
  next[index] = Number(next[index]) + delta
  applyMove(next)
}

// ------------------------------------------------------------- key editor
function renderKeyEditor() {
  const editor = document.getElementById('key-editor')
  const key = state.selectedKey
  const track = state.tracks.find((item) => item.keys.includes(key))
  if (!key || !track) {
    editor.classList.add('hidden')
    editor.replaceChildren()
    return
  }
  const poseFields = (property, label, step, flag) => {
    const pose = keyPose(track, key, property)
    return ['X', 'Y', 'Z'].map((axis, index) => keyField(label + ' ' + axis, pose?.[index], step, (value) => {
      const current = keyPose(track, key, property) || pose
      if (!current) return
      key[property] = current.slice(0, 3)
      key[property][index] = value
      key[flag] = true
      schedulePush()
      renderMoveStrip()
      editor.querySelectorAll('input[data-pose="' + property + '"]').forEach((input, axisIndex) => {
        input.value = formatKeyValue(key[property][axisIndex])
      })
    }, { disabled: !pose, 'data-pose': property }))
  }
  editor.classList.remove('hidden')
  editor.replaceChildren(
    h('div', { class: 'title', text: '关键帧 · ' + track.name }),
    h('div', { class: 'key-fields' },
      keyField('时间 (秒)', key.t, 0.001, (value) => { key.t = uniqueKeyTime(track, key, value); schedulePush(); return key.t }),
      ...poseFields('pos', '位置', 0.01, 'hasPosition'),
      ...poseFields('rot', '朝向', 0.5, 'hasRotation'),
      keyColorField('颜色', key.color || track.color, (value) => { key.color = value; schedulePush(); drawTimeline() }),
      keyField('亮度', typeof key.intensity === 'number' ? key.intensity : -1, 0.1, (value) => { key.intensity = value; schedulePush() }),
      keyField('范围', key.range, 0.1, (value) => { key.range = value; schedulePush() },
        { optional: true, min: 0, placeholder: '继承轨道', title: '留空继承轨道范围' }),
      lightById(track.id)?.type !== 2 || track.stageOwned ?
        keyField('聚光角 (°)', key.angle, 1, (value) => { key.angle = value; schedulePush() },
          { optional: true, min: 1, max: 179, placeholder: '继承轨道', title: '留空继承轨道聚光角' }) : null),
    h('div', { class: 'actions' },
      h('button', { class: 'btn', text: '抓当前值', onclick: () => captureCurrent(track, key) }),
      h('button', { class: 'btn btn-danger', text: '删除', onclick: () => deleteKey(track, key) })))
}

function formatKeyValue(value) { return Number.isFinite(value) ? value.toFixed(3) : '' }

function keyField(label, value, step, onChange, options = {}) {
  const { optional, ...attributes } = options
  const input = h('input', { type: 'number', step, value: formatKeyValue(value), ...attributes })
  input.addEventListener('change', () => {
    const next = input.valueAsNumber
    if (Number.isFinite(next)) {
      value = clamp(next, attributes.min ?? -Infinity, attributes.max ?? Infinity)
      value = onChange(value) ?? value
    } else if (optional && !input.validity.badInput) {
      value = undefined
      onChange(value)
    }
    input.value = formatKeyValue(value)
  })
  return h('label', { class: 'field' }, h('span', { class: 'field-label', text: label }), input)
}

function keyColorField(label, color, onChange) {
  const field = h('div', { class: 'field' }, h('span', { class: 'field-label', text: label }))
  const input = h('input', { type: 'color', value: rgbToHex(color) })
  input.addEventListener('input', () => onChange(hexToRgb(input.value)))
  field.append(input)
  return field
}

function captureCurrent(track, key) {
  const light = lightById(track.id)
  if (!light?.pos || !light.rot) { toast('无法读取这盏灯的位置和朝向'); return }
  key.pos = light.pos.slice(0, 3)
  key.rot = light.rot.slice(0, 3)
  key.hasPosition = true
  key.hasRotation = true
  if (Number.isFinite(light.range)) key.range = light.range
  if (Number.isFinite(light.angle) && light.type !== 2) key.angle = light.angle
  renderMoveStrip()
  renderKeyEditor()
  schedulePush()
}

function deleteKey(track, key) {
  const index = track.keys.indexOf(key)
  if (index >= 0) track.keys.splice(index, 1)
  state.selectedKey = null
  renderTracks()
  schedulePush()
}

// ---------------------------------------------------------------- publish
function setTrackControlsLocked(locked) {
  for (const id of ['light-list', 'track-list', 'move-strip', 'key-editor', 'tl-canvas', 'tl-add',
    'tl-capture', 'tl-delete', 'follow', 'btn-create', 'create-backdrop', 'btn-presets', 'modal-backdrop', 'btn-reset',
    'stage-yield', 'stage-return', 'clock-source', 'stage-takeover-all', 'stage-release-all', 'btn-import-json']) {
    document.getElementById(id).inert = locked
  }
  renderStageLight()
}

function queueTrackPush(delay = 160) {
  clearTimeout(state.pushTimer)
  state.pushTimer = setTimeout(() => {
    state.pushTimer = null
    pushTracks().catch((error) => toast('同步失败：' + error.message))
  }, delay)
}

function schedulePush(delay) {
  state.trackEditRevision += 1
  queueTrackPush(delay)
}

function pushTracks() {
  if (state.stageTracksStale || !hasLocalTrackEdits()) return state.pendingTrackPush
  const revision = state.trackEditRevision
  const payload = { follow: state.follow, tracks: serializeTracks() }
  state.pendingTrackWrites += 1
  const write = state.pendingTrackPush.then(async () => {
    if (state.stageTracksStale || revision <= state.syncedTrackEditRevision) return
    await request('lighting.tracks.set', payload)
    state.syncedTrackEditRevision = revision
  }).finally(() => { state.pendingTrackWrites -= 1 })
  state.pendingTrackPush = write.catch(() => {})
  return write
}

async function flushTrackEdits() {
  clearTimeout(state.pushTimer)
  state.pushTimer = null
  await state.pendingTrackPush
  if (hasLocalTrackEdits()) await pushTracks()
  if (hasLocalTrackEdits()) throw new Error('正在同步舞台灯，请稍后重试')
}

// ----------------------------------------------------------------- canvas
const canvas = () => document.getElementById('tl-canvas')

function drawTimeline() {
  const element = canvas()
  if (!element) return
  const dpr = window.devicePixelRatio || 1
  const width = element.clientWidth
  const height = element.clientHeight
  if (element.width !== Math.round(width * dpr) || element.height !== Math.round(height * dpr)) {
    element.width = Math.round(width * dpr)
    element.height = Math.round(height * dpr)
  }
  const ctx = element.getContext('2d')
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0)
  ctx.clearRect(0, 0, width, height)

  const gutter = 150
  const rulerH = 24
  const laneH = 36
  const duration = timelineDuration()
  const viewSeconds = Math.max(4, (width - gutter) / state.pxPerSec)
  state.scrollT = clamp(state.scrollT, 0, Math.max(0, duration - viewSeconds * 0.5))

  // 背景与标尺
  ctx.fillStyle = '#0c0e11'
  ctx.fillRect(0, 0, width, height)
  ctx.fillStyle = '#12151a'
  ctx.fillRect(0, 0, width, rulerH)
  ctx.fillStyle = '#151920'
  ctx.fillRect(0, 0, gutter, height)
  ctx.strokeStyle = '#262b34'
  ctx.beginPath()
  ctx.moveTo(0, rulerH + 0.5)
  ctx.lineTo(width, rulerH + 0.5)
  ctx.moveTo(gutter + 0.5, 0)
  ctx.lineTo(gutter + 0.5, height)
  ctx.stroke()

  // 时间刻度
  const step = chooseTickStep(state.pxPerSec)
  const firstTick = Math.floor(state.scrollT / step) * step
  ctx.font = '10px Consolas, monospace'
  ctx.textBaseline = 'middle'
  for (let t = firstTick; ; t += step) {
    const x = gutter + (t - state.scrollT) * state.pxPerSec
    if (x > width) break
    if (x < gutter) continue
    ctx.strokeStyle = '#1e232b'
    ctx.beginPath()
    ctx.moveTo(x + 0.5, rulerH)
    ctx.lineTo(x + 0.5, height)
    ctx.stroke()
    ctx.fillStyle = '#6f7987'
    ctx.fillText(formatTick(t), x + 4, rulerH / 2 + 1)
  }

  // 轨道
  state.tracks.forEach((track, index) => {
    const top = rulerH + index * laneH
    if (top > height) return
    if (index % 2 === 0) {
      ctx.fillStyle = 'rgba(255,255,255,0.02)'
      ctx.fillRect(0, top, width, laneH)
    }
    ctx.fillStyle = state.selectedTrackId === track.id ? '#f2c14e' : '#c9d2df'
    ctx.font = (state.selectedTrackId === track.id ? 'bold ' : '') + '11px "Microsoft YaHei UI", sans-serif'
    ctx.fillText(clipText(ctx, track.name, gutter - 20), 10, top + laneH / 2)
    ctx.strokeStyle = '#1a1e25'
    ctx.beginPath()
    ctx.moveTo(0, top + laneH + 0.5)
    ctx.lineTo(width, top + laneH + 0.5)
    ctx.stroke()

    const centerY = top + laneH / 2
    for (const key of track.keys) {
      const x = gutter + (key.t - state.scrollT) * state.pxPerSec
      if (x < gutter - 8 || x > width + 8) continue
      const selected = state.selectedKey === key
      ctx.beginPath()
      ctx.moveTo(x, centerY - 6)
      ctx.lineTo(x + 6, centerY)
      ctx.lineTo(x, centerY + 6)
      ctx.lineTo(x - 6, centerY)
      ctx.closePath()
      ctx.fillStyle = !key.enabled ? '#5b6472' : selected ? '#ffe08a' : '#f2c14e'
      ctx.fill()
      ctx.strokeStyle = selected ? '#fff4cf' : '#8a6a1f'
      ctx.lineWidth = selected ? 2 : 1
      ctx.stroke()
      ctx.lineWidth = 1
    }
  })

  // 时钟读数
  const timeLabel = document.getElementById('tl-time')
  const durationLabel = document.getElementById('tl-duration')
  const playhead = liveTime()
  if (timeLabel) timeLabel.textContent = formatTime(playhead)
  if (durationLabel) durationLabel.textContent = formatTime(duration)
  const x = gutter + (playhead - state.scrollT) * state.pxPerSec
  if (x >= gutter - 1 && x <= width) {
    ctx.strokeStyle = '#ff6b6b'
    ctx.beginPath()
    ctx.moveTo(x + 0.5, rulerH)
    ctx.lineTo(x + 0.5, height)
    ctx.stroke()
    ctx.fillStyle = '#ff6b6b'
    ctx.beginPath()
    ctx.moveTo(x - 5, rulerH - 8)
    ctx.lineTo(x + 5, rulerH - 8)
    ctx.lineTo(x, rulerH)
    ctx.closePath()
    ctx.fill()
    ctx.fillStyle = '#ffd9d9'
    ctx.font = '10px Consolas, monospace'
    ctx.fillText(formatTime(playhead), Math.min(x + 6, width - 70), rulerH / 2 + 1)
  }

  if (state.tracks.length === 0) {
    ctx.fillStyle = '#5d6675'
    ctx.font = '12px "Microsoft YaHei UI", sans-serif'
    ctx.textAlign = 'center'
    ctx.fillText('把场景灯光加入灯组后，这里会出现时间轴轨道', gutter + (width - gutter) / 2, rulerH + 40)
    ctx.textAlign = 'left'
  }
}

function clipText(ctx, text, maxWidth) {
  if (ctx.measureText(text).width <= maxWidth) return text
  let clipped = text
  while (clipped.length > 1 && ctx.measureText(clipped + '…').width > maxWidth) clipped = clipped.slice(0, -1)
  return clipped + '…'
}

function chooseTickStep(pxPerSec) {
  const candidates = [0.1, 0.25, 0.5, 1, 2, 5, 10, 15, 30, 60, 120]
  for (const step of candidates) if (step * pxPerSec >= 70) return step
  return 300
}

function formatTick(seconds) {
  if (seconds >= 60) {
    const minutes = Math.floor(seconds / 60)
    const rest = seconds - minutes * 60
    return minutes + ':' + String(Math.round(rest)).padStart(2, '0')
  }
  return seconds % 1 === 0 ? String(seconds) + 's' : seconds.toFixed(1) + 's'
}

function canvasPoint(event) {
  const element = canvas()
  const rect = element.getBoundingClientRect()
  return { x: event.clientX - rect.left, y: event.clientY - rect.top, width: rect.width, height: rect.height }
}

function timeAtX(x, width) {
  const gutter = 150
  return state.scrollT + (x - gutter) / state.pxPerSec
}

function trackAtY(y) {
  const rulerH = 24
  const laneH = 36
  const index = Math.floor((y - rulerH) / laneH)
  return index >= 0 && index < state.tracks.length ? state.tracks[index] : null
}

function keyAt(track, x, y) {
  if (!track) return null
  const index = state.tracks.indexOf(track)
  const centerY = 24 + index * 36 + 18
  if (Math.abs(y - centerY) > 12) return null
  const gutter = 150
  let best = null
  let bestDistance = 9
  for (const key of track.keys) {
    const keyX = gutter + (key.t - state.scrollT) * state.pxPerSec
    const distance = Math.abs(keyX - x)
    if (distance < bestDistance) { best = key; bestDistance = distance }
  }
  return best
}

function scrubTo(time) {
  state.previewTime = clamp(time, 0, timelineDuration())
  request('lighting.preview', { time: state.previewTime }).catch(() => {})
}

function addKeyAt(track, time) {
  const existing = track.keys.find((key) => Math.abs(key.t - time) < 0.01)
  if (existing) { state.selectedKey = existing; renderKeyEditor(); return }
  const light = lightById(track.id)
  const reference = track.keys.slice().sort((a, b) => a.t - b.t)
  const previous = reference.filter((key) => key.t <= time).pop() || reference[0]
  const pos = light?.pos || (previous && keyPose(track, previous, 'pos'))
  const rot = light?.rot || (previous && keyPose(track, previous, 'rot'))
  const key = {
    t: time, enabled: light?.enabled ?? previous?.enabled ?? true,
    pos: pos?.slice(0, 3), rot: rot?.slice(0, 3), hasPosition: Boolean(pos), hasRotation: Boolean(rot),
    color: (track.color || [1, 1, 1]).slice(0, 3),
    intensity: typeof track.intensity === 'number' ? track.intensity : 1,
  }
  track.keys.push(key)
  state.selectedKey = key
  state.selectedTrackId = track.id
  renderTracks()
  schedulePush()
}

// Keep a dragged key clear of an existing key at the same instant: identical
// times are collapsed to the last entry on load, which would silently drop a key.
function uniqueKeyTime(track, key, time) {
  const minimum = 1e-3
  let value = clamp(time, 0, 36000)
  for (let pass = 0; pass < 4; ++pass) {
    const hit = track.keys.find((other) => other !== key && Math.abs(other.t - value) < minimum)
    if (!hit) break
    value = hit.t + minimum <= 36000 ? hit.t + minimum : hit.t - minimum
  }
  return clamp(value, 0, 36000)
}

function redrawTimelineSoon() {
  if (state.timelineFrame) return
  state.timelineFrame = requestAnimationFrame(() => {
    state.timelineFrame = 0
    drawTimeline()
  })
}

function endTimelineDrag(commit) {
  const dragging = state.dragging
  state.dragging = null
  if (dragging && dragging.mode === 'key') {
    if (dragging.pointerId !== undefined && canvas().hasPointerCapture?.(dragging.pointerId)) {
      canvas().releasePointerCapture(dragging.pointerId)
    }
    if (commit) schedulePush()
    drawTimeline()
  }
  if (state.stageTracksStale) pollStageLight()
  else refreshTracksFromNative()
}

function initCanvasEvents() {
  const element = canvas()
  element.addEventListener('pointerdown', (event) => {
    if (event.button === 2 || !event.isPrimary) return
    const point = canvasPoint(event)
    element.setPointerCapture?.(event.pointerId)
    if (point.y < 24) {
      scrubTo(timeAtX(point.x, point.width))
      state.dragging = { mode: 'scrub', pointerId: event.pointerId }
      drawTimeline()
      return
    }
    const track = trackAtY(point.y)
    if (!track) {
      element.releasePointerCapture?.(event.pointerId)
      return
    }
    const key = keyAt(track, point.x, point.y)
    if (key) {
      event.preventDefault()
      state.selectedTrackId = track.id
      state.selectedKey = key
      state.dragging = { mode: 'key', track, key, pointerId: event.pointerId,
        offset: key.t - timeAtX(point.x, point.width) }
      renderTracks()
      drawTimeline()
    } else {
      state.selectedTrackId = track.id
      scrubTo(timeAtX(point.x, point.width))
      state.dragging = { mode: 'scrub', pointerId: event.pointerId }
      renderTracks()
      drawTimeline()
    }
  })
  element.addEventListener('pointermove', (event) => {
    if (!state.dragging || event.pointerId !== state.dragging.pointerId) return
    const point = canvasPoint(event)
    if (state.dragging.mode === 'scrub') {
      scrubTo(timeAtX(point.x, point.width))
      redrawTimelineSoon()
      return
    }
    const { track, key, offset } = state.dragging
    // Redraw on every move so the diamond follows the cursor instead of waiting for a poll.
    key.t = uniqueKeyTime(track, key, timeAtX(point.x, point.width) + offset)
    track.keys.sort((a, b) => a.t - b.t)
    if (state.selectedKey === key) renderMoveStrip()
    redrawTimelineSoon()
  })
  element.addEventListener('pointerup', (event) => {
    if (!state.dragging || event.pointerId !== state.dragging.pointerId) return
    endTimelineDrag(true)
  })
  element.addEventListener('pointercancel', (event) => {
    if (!state.dragging || event.pointerId !== state.dragging.pointerId) return
    endTimelineDrag(true)
  })
  element.addEventListener('lostpointercapture', (event) => {
    if (!state.dragging || event.pointerId !== state.dragging.pointerId) return
    endTimelineDrag(true)
  })
  element.addEventListener('dblclick', (event) => {
    const point = canvasPoint(event)
    const track = trackAtY(point.y)
    if (!track) return
    addKeyAt(track, timeAtX(point.x, point.width))
  })
  element.addEventListener('contextmenu', (event) => {
    const point = canvasPoint(event)
    const track = trackAtY(point.y)
    const key = keyAt(track, point.x, point.y)
    if (!key) return
    event.preventDefault()
    deleteKey(track, key)
  })
  element.addEventListener('wheel', (event) => {
    event.preventDefault()
    if (event.ctrlKey) {
      const factor = event.deltaY < 0 ? 1.2 : 1 / 1.2
      state.pxPerSec = clamp(state.pxPerSec * factor, 8, 600)
    } else {
      state.scrollT = Math.max(0, state.scrollT + (event.deltaY / state.pxPerSec) * 0.6)
    }
  }, { passive: false })
}

// ------------------------------------------------------------------ modal
async function openPresets() {
  document.getElementById('modal-backdrop').classList.remove('hidden')
  await refreshPresets()
}

async function refreshPresets() {
  const list = document.getElementById('preset-list')
  list.replaceChildren()
  try {
    const result = await request('lighting.presets', {})
    const items = Array.isArray(result.items) ? result.items : []
    if (items.length === 0) {
      list.append(h('div', { class: 'preset-empty', text: '还没有预设' }))
      return
    }
    for (const item of items) {
      list.append(h('div', { class: 'preset-row' },
        h('span', { class: 'name', text: item.name }),
        h('button', { class: 'btn', text: '载入', onclick: () => loadPreset(item.name) }),
        h('button', { class: 'btn btn-danger', text: '删除', onclick: () => removePreset(item.name) })))
    }
  } catch (error) {
    list.append(h('div', { class: 'preset-empty', text: '读取失败：' + error.message }))
  }
}

async function savePreset() {
  const input = document.getElementById('preset-name')
  const name = input.value.trim()
  if (!name) { toast('先填一个预设名'); return }
  if (state.trackOperation || state.stageAction || state.dragging) return
  state.trackOperation = true
  setTrackControlsLocked(true)
  try {
    await flushTrackEdits()
    await request('lighting.preset.save', { name })
    toast('已保存预设：' + name)
    input.value = ''
    await refreshPresets()
  } catch (error) {
    toast('保存失败：' + error.message)
  } finally {
    state.trackOperation = false
    setTrackControlsLocked(false)
  }
}

async function loadPreset(name) {
  if (state.trackOperation || state.stageAction || state.dragging) return
  state.trackOperation = true
  setTrackControlsLocked(true)
  try {
    await flushTrackEdits()
    await request('lighting.preset.load', { name })
    const result = await request('lighting.tracks.get')
    state.selectedTrackId = result.tracks?.[0]?.id ?? null
    state.selectedKey = null
    applyTracks(result)
    document.getElementById('modal-backdrop').classList.add('hidden')
    toast('已载入预设：' + name)
    // Preset rigs bind on the game thread. Scan updates also refresh the track bindings.
    state.tracksStale = true
  } catch (error) {
    toast('载入失败：' + error.message)
  } finally {
    state.trackOperation = false
    setTrackControlsLocked(false)
    pollStageLight()
  }
}

async function removePreset(name) {
  try {
    await request('lighting.preset.delete', { name })
    await refreshPresets()
  } catch (error) {
    toast('删除失败：' + error.message)
  }
}

// ---------------------------------------------------------------- actor
function actorElements() {
  return {
    background: document.getElementById('actor-backdrop'),
    status: document.getElementById('actor-status'),
    enabled: document.getElementById('actor-enabled'),
    additive: document.getElementById('actor-additive'),
    label: document.getElementById('actor-additive-label'),
    multi: document.getElementById('actor-multi'),
    multiStatus: document.getElementById('actor-multi-status'),
    mmd: document.getElementById('actor-mmd'),
    mmdStatus: document.getElementById('actor-mmd-status'),
    mmdRim: document.getElementById('actor-mmd-rim'),
    mmdRimLabel: document.getElementById('actor-mmd-rim-label'),
    mmdAmbient: document.getElementById('actor-mmd-ambient'),
    mmdAmbientLabel: document.getElementById('actor-mmd-ambient-label'),
  }
}

async function setActorRig(actorId, role, patch) {
  try {
    await request('lighting.actorRigControl', { actorId, role, ...patch })
    state.actorRigRefreshAt = 0
    await pollState()
  } catch (error) {
    toast('角色补光设置失败：' + error.message)
  }
}

function actorRigLabel(actor) {
  // Real per-actor name from the game model/GakuMotion mapping; never the globally
  // selected idol. Identity stays the numeric actor id, the name is display only.
  const name = String(actor.name || '').trim() || String(actor.character || '').trim().toUpperCase()
  return (name || '未知角色') + ' · #' + actor.id
}

function renderActorRigControls() {
  const root = document.getElementById('actor-rig-controls')
  if (!root) return
  const actors = state.actorRigs || []
  const key = actors.map(actor => actor.id).join(',')
  if (key !== state.actorRigKey) {
    state.actorRigKey = key
    state.actorRigInputs.clear()
    state.actorRigTitles.clear()
    root.replaceChildren()
    for (const actor of actors) {
      const title = h('strong', { text: actorRigLabel(actor) })
      state.actorRigTitles.set(actor.id, title)
      const section = h('section', { class: 'actor-rig-card' }, title)
      for (const [role, label] of [['key', '主光'], ['rim', '轮廓光']]) {
        const rig = (actor.rig || []).find(item => item.role === role)
        if (!rig) continue
        const enabled = h('input', { type: 'checkbox', checked: rig.enabled, onchange: event => setActorRig(actor.id, role, { enabled: event.target.checked }) })
        const value = h('span', { class: 'actor-rig-value', text: Number(rig.intensity).toFixed(1) })
        const range = h('input', {
          type: 'range', min: '0', max: '20', step: '0.1', value: rig.intensity,
          oninput: event => { value.textContent = Number(event.target.value).toFixed(1) },
          onchange: event => setActorRig(actor.id, role, { intensity: Number(event.target.value) }),
        })
        section.append(h('div', { class: 'actor-rig-row' }, h('label', {}, enabled, label), range, value))
        state.actorRigInputs.set(actor.id + '/' + role, { enabled, range, value })
      }
      root.append(section)
    }
    if (!root.children.length) root.append(h('div', { class: 'hint', text: '启用多人补光并识别到角色后，可分别调整每人的主光与轮廓光。' }))
    return
  }
  // Only refresh values in place: rebuilding nodes here would destroy a range input mid-drag.
  for (const actor of actors) {
    const title = state.actorRigTitles.get(actor.id)
    const wanted = actorRigLabel(actor)
    if (title && title.textContent !== wanted) title.textContent = wanted
    for (const [role] of [['key'], ['rim']]) {
      const rig = (actor.rig || []).find(item => item.role === role)
      const inputs = state.actorRigInputs.get(actor.id + '/' + role)
      if (!rig || !inputs) continue
      if (document.activeElement !== inputs.enabled) inputs.enabled.checked = Boolean(rig.enabled)
      if (document.activeElement !== inputs.range) {
        const next = String(Number(rig.intensity))
        if (inputs.range.value !== next) inputs.range.value = next
        inputs.value.textContent = Number(rig.intensity).toFixed(1)
      }
    }
  }
}

function renderActorStatus() {
  const elements = actorElements()
  if (!elements.status) return
  const actor = state.actor || {}
  if (actor.found) {
    elements.status.textContent = '已找到人物打光 Volume：附加光 ' + Number(actor.additive ?? 0).toFixed(2) + (actor.enabled ? '（接管中）' : '')
  } else {
    elements.status.textContent = '未找到人物打光 Volume' + (actor.status ? '（' + actor.status + '）' : '')
  }
  if (!elements.enabled.checked) elements.enabled.checked = Boolean(actor.enabled)
  elements.label.textContent = '附加光强度 ' + Number(elements.additive.value).toFixed(2)
  const mmdActive = Boolean(actor.mmdMaterials)
  if (!elements.mmd || !elements.mmdStatus) return
  elements.mmd.checked = mmdActive
  elements.mmdStatus.textContent = mmdActive ? '身体材质已启用（实验）' : '实验功能已停用（默认关闭；摄影棚不支持）'
  elements.mmdRim.disabled = !mmdActive
  elements.mmdAmbient.disabled = !mmdActive
  const actorCount = Number(actor.actorCount ?? 0)
  const rigged = Number(actor.riggedActors ?? 0)
  if (elements.multi && document.activeElement !== elements.multi) elements.multi.checked = Boolean(actor.multi)
  if (elements.multiStatus) {
    elements.multiStatus.textContent = '识别到 ' + actorCount + ' 个角色' +
      (rigged > 0 ? '（已配独立灯 ' + rigged + ' 人）' : '') +
      (actor.multiStatus ? ' · ' + actor.multiStatus : '')
  }
}

function openActorDialog() {
  const elements = actorElements()
  elements.background.classList.remove('hidden')
  elements.enabled.checked = Boolean(state.actor && state.actor.enabled)
  elements.additive.value = Number((state.actor && state.actor.additive) ?? 1)
  elements.multi.checked = Boolean(state.actor && state.actor.multi)
  renderActorStatus()
}

function closeActorDialog() {
  document.getElementById('actor-backdrop').classList.add('hidden')
}

async function applyActorLighting(enabled) {
  const elements = actorElements()
  const additive = Number(elements.additive.value) || 0
  // toon 强度与轮廓锐度已不再写入人物（只覆盖阴影倍率），固定默认值
  const strength = 1
  const rimPower = 3
  try {
    await request('lighting.actor', { enabled, additive, strength, rimPower })
    state.actor = { ...state.actor, enabled, additive, strength, rimPower }
    renderActorStatus()
    toast(enabled ? '已接管人物附加光：' + additive.toFixed(2) : '已停止接管人物打光')
  } catch (error) {
    toast('人物打光设置失败：' + error.message)
  }
}

async function applyMmdMaterials(enabled) {
  try {
    await request('lighting.mmdMaterials', { enabled })
    await pollState()
  } catch (error) {
    toast('MMD 材质设置失败：' + error.message)
  }
}

async function applyMmdParams(values) {
  try {
    await request('lighting.mmdParams', values)
  } catch (error) {
    toast('MMD 参数设置失败：' + error.message)
  }
}

async function applyActorMulti(enabled) {
  try {
    await request('lighting.actorMulti', { enabled })
    state.actor = { ...state.actor, multi: enabled }
    renderActorStatus()
    toast(enabled ? '已开启多人独立补光：每个角色各配一套 Key/Rim 灯' : '已关闭多人独立补光（自建灯已关闭）')
  } catch (error) {
    toast('多人补光设置失败：' + error.message)
  }
}

// ---------------------------------------------------------------- create
function openCreateDialog() {
  document.getElementById('create-backdrop').classList.remove('hidden')
}

function closeCreateDialog() {
  document.getElementById('create-backdrop').classList.add('hidden')
}

async function confirmCreate() {
  const kind = document.getElementById('create-kind').value
  const color = hexToRgb(document.getElementById('create-color').value)
  const intensity = Number(document.getElementById('create-intensity').value) || 3
  const range = Number(document.getElementById('create-range').value) || 16
  const angle = Number(document.getElementById('create-angle').value) || 45
  const place = document.getElementById('create-place').value
  const template = selectedLight() || state.lights[0] || null
  if (place === 'beside' && !template) {
    toast('「选中灯旁边」需要场景中至少有一盏灯；请改用「镜头前」或「手动坐标」')
    return
  }
  const payload = { kind, color, intensity, range, angle, atCamera: false }
  if (template) payload.templateId = template.id

  if (place === 'camera') {
    payload.atCamera = true
  } else if (place === 'beside') {
    const reference = template
    payload.position = [reference.pos[0], reference.pos[1] + 0.5, reference.pos[2]]
    payload.rotation = reference.rot.slice(0, 3)
  } else {
    payload.position = [
      Number(document.getElementById('create-x').value) || 0,
      Number(document.getElementById('create-y').value) || 0,
      Number(document.getElementById('create-z').value) || 0,
    ]
    payload.rotation = [55, 0, 0]
  }

  try {
    const result = await request('lighting.create', payload)
    closeCreateDialog()
    toast('已新建：' + result.name + '，等待场景刷新…')
    await waitForCreatedLight(result.name)
  } catch (error) {
    toast('新建失败：' + error.message)
  }
}

async function waitForCreatedLight(name) {
  for (let attempt = 0; attempt < 12; attempt += 1) {
    await sleep(400)
    try {
      const result = await request('lighting.lights', {})
      if (result.revision !== state.scanRevision) {
        state.scanRevision = result.revision
        state.lights = Array.isArray(result.lights) ? result.lights : []
        renderLights()
      }
    } catch (error) { /* 继续重试 */ }
    const light = state.lights.find((item) => item.name === name)
    if (light) {
      addTrack(light)
      toast('已加入灯组：' + name)
      return
    }
  }
  toast('新建成功，但场景里暂时没找到这盏灯')
}

// ------------------------------------------------------------------- init
function showPane(name) {
  for (const [key, id] of [['stage', 'pane-stage'], ['light', 'pane-light'], ['arrange', 'pane-arrange'], ['play', 'pane-play']]) {
    const pane = document.getElementById(id)
    if (pane) pane.classList.toggle('hidden', key !== name)
  }
  for (const button of document.querySelectorAll('.tab')) button.classList.toggle('active', button.dataset.tab === name)
  state.pane = name
  if (name === 'arrange') requestAnimationFrame(() => drawTimeline())
}

async function initialize() {
  if (!bridgeAvailable) {
    document.getElementById('scan-note').textContent = 'WebView2 桥不可用：请从 GakuLoader 面板打开本页'
    return
  }
  initCanvasEvents()
  state.tracksStale = true
  await pollStageLight()
  await pollState()
  await pollLights()
  setInterval(pollStageLight, 850)
  setInterval(pollState, 400)
  setInterval(pollLights, 1200)
  setInterval(() => { if (!state.dragging) drawTimeline() }, 66)
}

document.getElementById('search').addEventListener('input', renderLights)
document.getElementById('follow').addEventListener('change', (event) => {
  state.follow = event.target.checked
  schedulePush(0)
})
document.getElementById('btn-rescan').addEventListener('click', async () => {
  try { await request('lighting.scan', {}); toast('已请求重新扫描'); } catch (error) { toast('扫描失败：' + error.message) }
})
let resetArmed = false
let resetArmTimer = 0
document.getElementById('btn-reset').addEventListener('click', async (event) => {
  const button = event.currentTarget
  if (!resetArmed) {
    resetArmed = true
    button.textContent = '确认复位？'
    clearTimeout(resetArmTimer)
    resetArmTimer = setTimeout(() => { resetArmed = false; button.textContent = '复位' }, 3000)
    return
  }
  resetArmed = false
  clearTimeout(resetArmTimer)
  button.textContent = '复位'
  if (state.trackOperation || state.stageAction || state.dragging) return
  state.trackOperation = true
  setTrackControlsLocked(true)
  try {
    await flushTrackEdits()
    await request('lighting.reset', {})
    state.tracks = []
    state.selectedTrackId = null
    state.selectedKey = null
    state.follow = false
    document.getElementById('follow').checked = false
    renderTracks()
    renderLights()
    toast('已复位')
  } catch (error) {
    toast('复位失败：' + error.message)
  } finally {
    state.trackOperation = false
    setTrackControlsLocked(false)
    pollStageLight()
  }
})
document.getElementById('show-markers').addEventListener('change', async (event) => {
  state.markers = event.target.checked
  state.markersTouchedAt = performance.now()
  try { await request('lighting.markers', { enabled: state.markers }) } catch (error) { toast('切换灯位显示失败：' + error.message) }
})
document.getElementById('keyboard-toggle').addEventListener('change', async (event) => {
  state.keyboard = event.target.checked
  try { await request('lighting.keyboard', { enabled: state.keyboard }) } catch (error) { toast('键盘控制切换失败：' + error.message) }
})
document.getElementById('btn-actor').addEventListener('click', openActorDialog)
document.getElementById('actor-close').addEventListener('click', closeActorDialog)
document.getElementById('actor-backdrop').addEventListener('click', (event) => {
  if (event.target.id === 'actor-backdrop') closeActorDialog()
})
document.getElementById('actor-additive').addEventListener('input', (event) => {
  document.getElementById('actor-additive-label').textContent = '附加光强度 ' + Number(event.target.value).toFixed(2)
})
document.getElementById('actor-multi').addEventListener('change', (event) => applyActorMulti(event.target.checked))
document.getElementById('actor-mmd').addEventListener('change', (event) => applyMmdMaterials(event.target.checked))
document.getElementById('actor-mmd-rim').addEventListener('input', (event) => {
  const value = Number(event.target.value)
  document.getElementById('actor-mmd-rim-label').textContent = `MMD 轮廓光 ${value.toFixed(2)}`
  applyMmdParams({ rimStrength: value })
})
document.getElementById('actor-mmd-ambient').addEventListener('input', (event) => {
  const value = Number(event.target.value)
  document.getElementById('actor-mmd-ambient-label').textContent = `MMD 环境光 ${value.toFixed(2)}`
  applyMmdParams({ ambient: value })
})
document.getElementById('actor-apply').addEventListener('click', () => applyActorLighting(true))
document.getElementById('actor-stop').addEventListener('click', () => {
  const elements = actorElements()
  elements.enabled.checked = false
  applyActorLighting(false)
})
document.getElementById('btn-create').addEventListener('click', openCreateDialog)
document.getElementById('create-close').addEventListener('click', closeCreateDialog)
document.getElementById('create-cancel').addEventListener('click', closeCreateDialog)
document.getElementById('create-confirm').addEventListener('click', confirmCreate)
document.getElementById('create-backdrop').addEventListener('click', (event) => {
  if (event.target.id === 'create-backdrop') closeCreateDialog()
})
document.getElementById('create-kind').addEventListener('change', (event) => {
  document.getElementById('create-angle').disabled = event.target.value === 'point'
})
document.getElementById('create-place').addEventListener('change', (event) => {
  document.getElementById('create-manual').classList.toggle('hidden', event.target.value !== 'manual')
})
document.getElementById('move-to-camera').addEventListener('click', moveToCamera)
for (const button of document.querySelectorAll('.move-buttons .btn')) {
  button.addEventListener('click', () => nudgeSelected(button.dataset.axis, Number(button.dataset.dir)))
}
for (const [id, axis] of [['move-x', 'x'], ['move-y', 'y'], ['move-z', 'z']]) {
  document.getElementById(id).addEventListener('change', (event) => {
    const selection = moveSelection()
    if (!selection || !selection.position) return
    const value = Number(event.target.value)
    if (!Number.isFinite(value)) return
    const next = selection.position.slice(0, 3)
    next[axis === 'x' ? 0 : axis === 'y' ? 1 : 2] = value
    applyMove(next)
  })
}
async function alignRig(mode) {
  const distance = Number(document.getElementById('rig-distance').value) || 6
  try {
    const result = await request('lighting.rig', { distance, mode })
    toast((mode === 'actor' ? '灯组已围到人物周围' : '灯组已对准镜头前方 ' + distance.toFixed(1) + ' m') + '（' + (result.moved ?? 0) + ' 盏）')
    const lights = await request('lighting.lights', {})
    state.lights = Array.isArray(lights.lights) ? lights.lights : []
    state.scanRevision = lights.revision
    renderLights()
    renderMoveStrip()
  } catch (error) {
    toast('灯组对准失败：' + error.message)
  }
}
document.getElementById('rig-align').addEventListener('click', () => alignRig('camera'))
document.getElementById('rig-actor').addEventListener('click', () => alignRig('actor'))
document.getElementById('ambient-dim').addEventListener('change', async (event) => {
  try {
    await request('lighting.ambient', { enabled: event.target.checked, level: 0.15 })
    toast(event.target.checked ? '已压低环境光（可关掉恢复）' : '已恢复环境光')
  } catch (error) {
    toast('环境光设置失败：' + error.message)
  }
})
document.getElementById('scene-lights').addEventListener('change', async (event) => {
  try {
    const result = await request('lighting.sceneLights', { enabled: event.target.checked })
    toast(event.target.checked ? ('已接管场景灯：关闭 ' + (result.changed ?? 0) + ' 盏') : '已恢复场景灯光')
  } catch (error) {
    toast('接管场景灯失败：' + error.message)
  }
})
document.getElementById('gain').addEventListener('change', async (event) => {
  const value = Number(event.target.value)
  if (!Number.isFinite(value)) return
  try { await request('lighting.gain', { value }) } catch (error) { toast('亮度倍率设置失败：' + error.message) }
})
document.getElementById('light-limit').addEventListener('change', async (event) => {
  const value = Number(event.target.value)
  if (!Number.isFinite(value)) return
  try { await request('lighting.limit', { limit: Math.round(value) }) } catch (error) { toast('灯上限设置失败：' + error.message) }
})
document.getElementById('btn-flash').addEventListener('click', async () => {
  try {
    await request('lighting.flash', { seconds: 2, intensity: 6 })
    toast('灯组全部白色高亮 2 秒')
  } catch (error) {
    toast('试亮失败：' + error.message)
  }
})
document.getElementById('btn-presets').addEventListener('click', openPresets)
document.getElementById('modal-close').addEventListener('click', () => document.getElementById('modal-backdrop').classList.add('hidden'))
document.getElementById('modal-backdrop').addEventListener('click', (event) => {
  if (event.target.id === 'modal-backdrop') event.target.classList.add('hidden')
})
document.getElementById('preset-save').addEventListener('click', savePreset)

document.getElementById('tl-add').addEventListener('click', () => {
  const track = trackById(state.selectedTrackId) || state.tracks[0]
  if (!track) { toast('先加入一盏灯'); return }
  addKeyAt(track, liveTime())
})
document.getElementById('tl-capture').addEventListener('click', () => {
  const track = state.tracks.find((item) => item.keys.includes(state.selectedKey))
  if (!track) { toast('先选中一个关键帧'); return }
  captureCurrent(track, state.selectedKey)
})
document.getElementById('tl-delete').addEventListener('click', () => {
  const track = state.tracks.find((item) => item.keys.includes(state.selectedKey))
  if (!track) { toast('先选中一个关键帧'); return }
  deleteKey(track, state.selectedKey)
})
document.getElementById('tl-zoom-in').addEventListener('click', () => { state.pxPerSec = clamp(state.pxPerSec * 1.3, 8, 600) })
document.getElementById('tl-zoom-out').addEventListener('click', () => { state.pxPerSec = clamp(state.pxPerSec / 1.3, 8, 600) })
document.getElementById('tl-fit').addEventListener('click', () => {
  const width = canvas().clientWidth
  state.scrollT = 0
  state.pxPerSec = clamp((width - 150) / timelineDuration(), 8, 600)
})

for (const button of document.querySelectorAll('.tab')) button.addEventListener('click', () => showPane(button.dataset.tab))
async function stageOption(method, params) {
  if (state.switchingStage || state.stageAction || state.stageBulk || state.trackOperation) return
  state.switchingStage = true
  state.stageActionRevision++
  renderStageLight()
  try {
    await request(method, params)
    applyStage(await request('lighting.stage.state'))
  } catch (error) {
    toast(error.message)
  } finally {
    state.switchingStage = false
    renderStageLight()
    pollStageLight()
  }
}
document.getElementById('clock-source').addEventListener('change', (event) =>
  stageOption('lighting.clock.select', {source: event.target.value}))
for (const [id, restore] of [['stage-yield', false], ['stage-return', true]]) {
  document.getElementById(id).addEventListener('click', () =>
    stageOption('lighting.stage.tracks', {stage: state.stage.stage, restore}))
}
document.getElementById('stage-takeover-all').addEventListener('click', takeoverAllStage)
document.getElementById('stage-release-all').addEventListener('click', releaseAllStage)
document.getElementById('btn-import-json').addEventListener('click', openImportDialog)
document.getElementById('import-close').addEventListener('click', closeImportDialog)
document.getElementById('import-cancel').addEventListener('click', closeImportDialog)
document.getElementById('import-backdrop').addEventListener('click', (event) => {
  if (event.target.id === 'import-backdrop') closeImportDialog()
})
document.getElementById('import-confirm').addEventListener('click', confirmImport)

const initialPane = location.hash.replace('#', '')
if (['stage', 'light', 'arrange', 'play'].includes(initialPane)) showPane(initialPane)

initialize()

// Art-Net commands execute on the plugin tick. Never arm on UI load.
let dmxRevision = 0
async function refreshDmx(action) {
  const rev = ++dmxRevision
  const el = key => document.getElementById('dmx-' + key)
  try {
    const result = await request('lighting.dmx', {action, live:el('mode').value === 'live'})
    if (rev !== dmxRevision) return
    el('status').textContent = result.busy ? '等待插件确认…' : result.note || '已关闭'
    el('start').disabled = el('export').disabled = el('mode').disabled = !!(result.busy || result.running)
    el('stop').disabled = !!result.busy || !result.running
    if (result.busy && action) setTimeout(() => refreshDmx(), 180)
  } catch (err) {
    if (rev === dmxRevision) el('status').textContent = err.message
  }
}
for (const action of ['start','stop','export']) {
  document.getElementById('dmx-' + action).addEventListener('click', () => refreshDmx(action))
}
if (bridgeAvailable) {
  refreshDmx()
  setInterval(() => { if (!document.hidden && !document.getElementById('pane-stage').classList.contains('hidden')) refreshDmx() },1000)
}
