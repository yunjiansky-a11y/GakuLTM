"""Headless Chromium + simulated GakuLoader WebView2. No game or user files."""
import json, os, shutil
from pathlib import Path
from playwright.sync_api import sync_playwright
root = Path(__file__).resolve().parents[1]
mock = """
window.chrome = window.chrome || {};
window.rig = {stage:'env_3d_live_hmsz001-00-noon', scene:-10, stock:true, stageClock:false,
  status:'native_active', commandRevision:0, changed:0, conflicts:19, fixtures:FIXTURES};
window.tracks = [];
window.chrome.webview = {
  addEventListener(_, cb) {this.cb=cb},
  postMessage({id, method, params}) {
    const s=window.rig;
    let result={};
    if(method==='lighting.state') result={available:true,version:'0.12.0-beta.2',playing:true,follow:true,
      time:1,duration:131.8,clockSource:s.stageClock?'gakustage':'gakumotion'};
    if(method==='lighting.clock.select') s.stageClock=params.source==='stage';
    if(method==='lighting.stage.tracks'){
      s.changed=params.restore?0:19;s.conflicts=params.restore?19:0;
      s.status=params.restore?'native_active':'ready';
    }
    if(method==='lighting.stage.state') result=s;
    if(method==='lighting.dmx') {
      if(params.action==='start') s.running=true;
      if(params.action==='stop') s.running=false;
      result={running:!!s.running,note:params.action==='export'?'exported':'ok'};
    }
    if(['lighting.stage.takeover','lighting.stage.release'].includes(method)){
      const f=s.fixtures.find(x=>x.id===params.id);
      f.leased=method==='lighting.stage.takeover';
      if (f.leased) window.tracks.push({...f,stageOwned:true,keys:[]});
      else window.tracks=window.tracks.filter(x=>x.id!==params.id);
      result={commandRevision:++s.commandRevision};
    }
    if(method==='lighting.tracks.get') result={tracks:window.tracks, follow:true};
    if(method==='lighting.tracks.set') window.tracks=params.tracks;
    if(method==='lighting.lights') result={lights:[],revision:1};
    const data=structuredClone({v:1,type:'response',id,ok:true,result});
    queueMicrotask(()=>this.cb({data}));
  }
}
"""
presets = [json.loads(f.read_text()) for f in sorted((root/'presets').glob('*.json'))]
assert len(presets)==2 and all(len(p['tracks'])==34 for p in presets)
fixtures=[dict(id=100+i,name=t['name'],path=t['path'],leased=False,beam=True)
          for i,t in enumerate(reversed(presets[0]['tracks']))]
with sync_playwright() as pw:
    browser = pw.chromium.launch(executable_path=os.environ.get("CHROMIUM") or shutil.which('chromium'))
    page=browser.new_page(viewport=dict(width=1024,height=720))
    page.set_default_timeout(4000)
    errors=[]
    page.on('pageerror',lambda err:errors.append(str(err)))
    page.add_init_script(mock.replace('FIXTURES',json.dumps(fixtures)))
    page.goto((root/'ui/index.html').as_uri())
    page.wait_for_selector('#stage-yield:visible')
    assert page.locator('#stage-takeover-all').is_disabled()
    page.select_option('#clock-source','stage')
    page.wait_for_function("document.getElementById('motion-pill').textContent==='GakuStage 播放中'")
    page.click('#stage-yield')
    page.wait_for_function("!document.getElementById('stage-takeover-all').disabled")
    assert page.locator('#stage-fixtures .light-row').count()==34
    page.click('#stage-takeover-all')
    page.wait_for_function('window.tracks.length===34 && !state.stageBulk')
    assert page.locator('#stage-return').is_disabled()
    page.click('#dmx-export')
    page.click('#dmx-start')
    assert page.locator('#dmx-mode').is_disabled()
    page.click('#dmx-stop')
    assert page.locator('#dmx-start').is_enabled()
    for preset in presets:
        message=page.evaluate('data=>importRigData(data)',preset)
        assert '34' in message
        assert page.evaluate('window.tracks.every(t=>t.stageOwned && t.keys.length && rig.fixtures.some(x=>x.id===t.id && x.path===t.path))')
    for scenario in ['wrongStage','ambiguous','missing','duplicate','invalidTime']:
        assert page.evaluate("""([data,key])=>{
          const s=structuredClone(rig)
          if(key==='wrongStage') data.stage='other'
          if(key==='ambiguous') s.fixtures.push(s.fixtures[0])
          if(key==='missing') s.fixtures.pop()
          if(key==='duplicate') data.tracks.push(data.tracks[0])
          if(key==='invalidTime') data.tracks[0].keys[0].t=-1
          try { matchRigTracks({state:data},s); return false } catch(e){return true}
        }""",[presets[0],scenario])
    page.click('[data-tab=stage]')
    page.click('#stage-release-all')
    page.wait_for_function('!window.tracks.length && !state.stageBulk')
    page.click('#stage-return')
    page.wait_for_function("rig.status==='native_active' && !rig.changed")
    assert not errors,errors
    print('PASS WebView mock: clock, handoff, 34 fixtures, both presets, invalid data, release, restore')
    browser.close()
