// The control page: plain HTML and JavaScript, no external files, laid out for a phone first.
#pragma once

#include <pgmspace.h>

static const char kSetupPage[] PROGMEM = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>AetherNode</title>
<style>
:root{color-scheme:light dark;--bg:#f6f6f4;--card:#fff;--ink:#1d1d1b;--mute:#6b6b66;--line:#ddddd8;--acc:#2f6fdb;--ok:#1f8a4c;--warn:#b25b00;--bad:#c0392b}
@media(prefers-color-scheme:dark){:root{--bg:#141413;--card:#1f1f1d;--ink:#eeeeea;--mute:#a3a39c;--line:#353532;--acc:#6d9cf0;--ok:#4cc07f;--warn:#e39a4a;--bad:#ef6b5b}}
*{box-sizing:border-box}body{margin:0;font:15px/1.45 system-ui,sans-serif;background:var(--bg);color:var(--ink)}
header{padding:14px 16px 0;display:flex;justify-content:space-between;align-items:baseline;gap:8px;flex-wrap:wrap}
h1{font-size:19px;margin:0}#sub{color:var(--mute);font-size:13px}
nav{display:flex;gap:4px;padding:10px 12px 0;overflow-x:auto;position:sticky;top:0;background:var(--bg);z-index:2}
nav button{border-radius:20px;white-space:nowrap}nav button.on{background:var(--ink);color:var(--bg);border-color:var(--ink)}
main{padding:4px 12px 60px;max-width:700px;margin:auto}.tab{display:none}.tab.on{display:block}
section{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:14px;margin:10px 0}
h2{font-size:15px;margin:0 0 10px}.row{display:flex;gap:8px;align-items:center;flex-wrap:wrap}
label{display:block;margin:8px 0 3px;color:var(--mute);font-size:13px}
input,select{padding:8px;border:1px solid var(--line);border-radius:7px;background:var(--bg);color:var(--ink);font:inherit}
input[type=text],input[type=password],input[type=number],select{width:100%}
input[type=checkbox]{width:auto}input[type=range]{flex:1;min-width:120px;accent-color:var(--acc)}
input[type=color]{width:44px;height:36px;padding:2px}
button{padding:8px 13px;border-radius:7px;border:1px solid var(--line);background:var(--bg);color:var(--ink);font:inherit;cursor:pointer}
button.pri{background:var(--acc);border-color:var(--acc);color:#fff}button.big{font-size:20px;padding:14px 0;flex:1;font-weight:600}
button.bad{border-color:var(--bad);color:var(--bad)}button.lit{background:var(--bad);border-color:var(--bad);color:#fff}
table{width:100%;border-collapse:collapse}td,th{padding:6px 4px;border-bottom:1px solid var(--line);text-align:left;font-size:14px;vertical-align:middle}
th{color:var(--mute);font-weight:500}.mute{color:var(--mute)}.ok{color:var(--ok)}.small{font-size:13px}
.kv{display:grid;grid-template-columns:auto 1fr;gap:3px 12px;font-size:14px}.kv b{font-weight:500;color:var(--mute)}
.light{border-top:1px solid var(--line);padding:10px 0}.light:first-child{border-top:0}
.tag{font-size:12px;padding:1px 7px;border-radius:10px;border:1px solid var(--line);color:var(--mute)}
.tag.park{border-color:var(--warn);color:var(--warn)}.tag.net{border-color:var(--ok);color:var(--ok)}
.cur{background:color-mix(in srgb,var(--acc) 14%,transparent)}
.lbl{width:34px;color:var(--mute);font-size:13px}
#msg{position:fixed;left:12px;right:12px;bottom:12px;max-width:660px;margin:auto;padding:10px 14px;border-radius:8px;background:var(--ink);color:var(--bg);display:none;z-index:5}
</style></head><body>
<header><h1 id="title">AetherNode</h1><span id="sub">Loading...</span></header>
<nav><button data-t="live" class="on">Live</button><button data-t="scenes">Scenes</button><button data-t="cues">Cues</button><button data-t="lights">Lights</button><button data-t="setup">Setup</button></nav>
<main>

<div class="tab on" id="t-live">
<section><div class="row"><span class="lbl">Master</span><input type="range" id="master" min="0" max="100"><span id="masterV" class="small" style="width:38px"></span></div>
<div class="row" style="margin-top:8px"><button id="bo" class="bad" onclick="blackout()">Blackout</button><button onclick="api('/api/release')">Release to network</button><span id="ctl" class="mute small"></span></div></section>
<section><h2>All lights</h2><div id="allL"></div></section>
<section><h2>Lights</h2><div id="live"></div></section>
</div>

<div class="tab" id="t-scenes">
<section><h2>Record what's lit now</h2>
<div class="row"><input type="text" id="recName" placeholder="Scene name" style="flex:2"><input type="number" id="recFade" value="2" min="0" max="600" step="0.1" style="flex:1" title="Fade (s)"><button class="pri" onclick="record()">Record</button></div>
<p class="mute small">Captures every light's current look, whoever is controlling it: set it in Live or from Onyx, then record. Fade is in seconds.</p></section>
<section><h2>Scenes</h2><table><tbody id="scenes"></tbody></table></section>
</div>

<div class="tab" id="t-cues">
<section><div class="row"><button class="big" onclick="api('/api/cue/back')">BACK</button><button class="big pri" onclick="api('/api/cue/go')">GO</button></div>
<p id="cueNow" class="mute small" style="margin:8px 0 0"></p></section>
<section><h2>Cue list</h2>
<table><thead><tr><th>#</th><th>Scene</th><th>Fade</th><th>Delay</th><th>Follow</th><th></th></tr></thead><tbody id="cues"></tbody></table>
<p class="row"><button onclick="addCue()">Add cue</button><button class="pri" onclick="saveShow()">Save cue list</button></p>
<p class="mute small">Fade blank = the scene's own fade. Follow runs the next cue by itself after this one's fade, plus the wait.</p></section>
</div>

<div class="tab" id="t-lights">
<section><h2>Pairing</h2>
<div class="row"><button class="pri" id="pairBtn">Start pairing</button><span id="pairInfo" class="mute"></span></div>
<p class="mute small">Pairs every new bulb that's powered on nearby, for 5 minutes, and gives each the next light number and DMX address. The BOOT button does the same.</p>
<div id="seen"></div></section>
<section><h2>Lights</h2><table><thead><tr><th>Light</th><th>Name</th><th>DMX</th><th></th></tr></thead><tbody id="lights"></tbody></table>
<p class="mute small">Tap a name to say where the light is.</p></section>
</div>

<div class="tab" id="t-setup">
<section><h2>Status</h2><div class="kv" id="status"></div></section>
<section><h2>Input</h2>
<div class="row"><div style="flex:1"><label>Universe</label><input id="universe" type="number" min="1" max="63999"></div>
<div style="flex:1"><label>First address</label><input id="startAddress" type="number" min="1" max="512"></div></div>
<label><input type="checkbox" id="sacn"> sACN (E1.31)</label><label><input type="checkbox" id="artnet"> Art-Net</label>
<label><input type="checkbox" id="multicast"> sACN multicast (wired networks only)</label>
<p><button class="pri" onclick="saveInput()">Save input</button></p></section>
<section><h2>Network</h2>
<label>Node name (also <span id="mdns"></span>)</label><input type="text" id="name">
<label>Wi-Fi network</label><div class="row"><select id="ssid" style="flex:1"></select><button onclick="scan()">Scan</button></div>
<label>Wi-Fi password <span id="passSet" class="mute"></span></label><input id="wifiPass" type="password" placeholder="leave blank to keep">
<label>Access-point password (8+ characters)</label><input id="apPass" type="password" placeholder="leave blank to keep">
<label><input type="checkbox" id="forceAp"> Always start the access point</label>
<p class="mute small">Saving network settings restarts the node.</p><p><button class="pri" onclick="saveNet()">Save and restart</button></p></section>
<section><h2>Security</h2>
<label>Admin password <span id="adminSet" class="mute"></span></label><input id="adminPass" type="password" placeholder="leave blank to keep">
<p class="row"><button class="pri" onclick="saveAdmin()">Save password</button><button onclick="clearAdmin()">Remove password</button></p>
<label>API token for Companion</label><div class="row"><input type="text" id="token" readonly style="flex:1"><button onclick="showToken()">Show</button><button onclick="newToken()">New</button></div>
<p class="mute small">Companion (Generic HTTP): POST http://<span class="nm"></span>.local/api/cue/go?token=... Only needed once an admin password is set. Mesh key: <span id="keySet"></span>, never shown here.</p></section>
<section><h2>System</h2><p class="row"><button onclick="api('/api/reboot',{}).then(()=>note('Restarting...'))">Restart</button></p></section>
</div>
</main><div id="msg"></div>
<script>
const $=id=>document.getElementById(id);let cfg=null,show=null,st=null,busy=0,editingCues=false;
function note(t){const m=$('msg');m.textContent=t;m.style.display='block';clearTimeout(note.t);note.t=setTimeout(()=>m.style.display='none',3500)}
function esc(s){return String(s??'').replace(/[&<>"]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]))}
async function api(u,b){const r=await fetch(u,{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(b||{})});
 const j=await r.json().catch(()=>({}));if(!r.ok){note(j.error||('Error '+r.status));throw new Error(j.error)}return j}
document.querySelectorAll('nav button').forEach(b=>b.onclick=()=>{document.querySelectorAll('nav button,.tab').forEach(x=>x.classList.remove('on'));b.classList.add('on');$('t-'+b.dataset.t).classList.add('on')});
// Sends a control at most every 80 ms while it's dragged; the last value always goes
const pend={};function throttled(key,fn){busy=Date.now();if(pend[key]){pend[key].fn=fn;return}pend[key]={fn};fn();setTimeout(function f(){const p=pend[key];delete pend[key];if(p&&p.fn!==fn)p.fn()},80)}
const hex=v=>'#'+v.map(x=>x.toString(16).padStart(2,'0')).join(''),unhex=h=>[1,3,5].map(i=>parseInt(h.substr(i,2),16));
function ctlRow(key,v){return '<div class="row"><span class="lbl">Dim</span><input type="range" min="0" max="255" value="'+v[0]+'" data-k="'+key+'" data-c="dim">'+
 '<input type="color" value="'+hex([v[1],v[2],v[3]])+'" data-k="'+key+'" data-c="rgb"></div><div class="row"><span class="lbl">White</span><input type="range" min="0" max="255" value="'+v[4]+'" data-k="'+key+'" data-c="w"></div>'}
function sendCtl(el){const k=el.dataset.k,c=el.dataset.c;const b={};if(c=='rgb'){[b.r,b.g,b.b]=unhex(el.value);}else b[c]=+el.value;
 if(k.startsWith('park')){throttled(k+c,()=>api('/api/park/'+k.slice(4),b));return}throttled(k+c,()=>api('/api/fixture/'+k,b))}
document.addEventListener('input',e=>{if(e.target.dataset&&e.target.dataset.c)sendCtl(e.target)});
$('master').oninput=e=>{$('masterV').textContent=e.target.value+'%';throttled('m',()=>api('/api/master',{value:e.target.value/100}))};
function blackout(){api('/api/blackout',{on:!st.blackout}).then(tick)}
function on(k,lvl){api('/api/fixture/'+k,{dim:lvl,fade:1})}
async function loadCfg(){cfg=await (await fetch('/api/config')).json();
 $('universe').value=cfg.universe;$('startAddress').value=cfg.startAddress;$('sacn').checked=cfg.sacn;$('artnet').checked=cfg.artnet;
 $('multicast').checked=cfg.multicast;$('name').value=cfg.name;$('mdns').textContent=cfg.name+'.local';$('forceAp').checked=cfg.forceAp;
 document.querySelectorAll('.nm').forEach(e=>e.textContent=cfg.name);
 $('passSet').textContent=cfg.wifiPassSet?'(set)':'';$('adminSet').textContent=cfg.adminPassSet?'(set)':'(none)';
 $('keySet').textContent=cfg.meshKeySet?'set':'NOT SET';
 const s=$('ssid');if(!s.options.length){s.innerHTML='<option value="">(none: access point only)</option>';if(cfg.wifiSsid)s.add(new Option(cfg.wifiSsid,cfg.wifiSsid,true,true))}}
async function loadShow(){show=await (await fetch('/api/show')).json();renderScenes();if(!editingCues)renderCues()}
function sceneName(id){const s=show.scenes.find(x=>x.id==id);return s?s.name:'(missing)'}
function renderScenes(){$('scenes').innerHTML=show.scenes.length?show.scenes.map(s=>'<tr><td><b>'+esc(s.name)+'</b><div class="mute small">Scene '+s.id+' &middot; '+s.fade+' s, '+s.lights.length+' lights'+(show.powerUpScene==s.id?' &middot; <span class="ok">power-up</span>':'')+'</div></td>'+
 '<td class="row" style="justify-content:flex-end"><button class="pri" onclick="api(\'/api/scene/'+s.id+'/go\')">Go</button><button onclick="rerecord('+s.id+')">Update</button>'+
 '<button onclick="powerUp('+s.id+')">'+(show.powerUpScene==s.id?'Not at power-up':'At power-up')+'</button><button class="bad" onclick="delScene('+s.id+')">x</button></td></tr>').join('')
 :'<tr><td class="mute">No scenes yet. Set a look in Live (or from Onyx) and record it.</td></tr>'}
function record(){api('/api/scene/record',{name:$('recName').value.trim(),fade:+$('recFade').value}).then(j=>{$('recName').value='';note('Recorded scene '+j.id);loadShow()})}
function rerecord(id){if(confirm('Replace "'+sceneName(id)+'" with what is lit now?'))api('/api/scene/record',{id,fade:show.scenes.find(x=>x.id==id).fade}).then(loadShow)}
function powerUp(id){api('/api/powerup',{scene:show.powerUpScene==id?0:id}).then(loadShow)}
function delScene(id){if(confirm('Delete "'+sceneName(id)+'"? Cues using it are removed too.'))api('/api/scene/'+id+'/delete').then(loadShow)}
function renderCues(){const opts=id=>show.scenes.map(s=>'<option value="'+s.id+'"'+(s.id==id?' selected':'')+'>'+esc(s.name)+'</option>').join('');
 $('cues').innerHTML=show.cues.length?show.cues.map((c,i)=>'<tr id="cue'+i+'"><td><a href="#" onclick="api(\'/api/cue/'+(i+1)+'/go\');return false">'+(i+1)+'</a></td><td><select data-i="'+i+'" data-f="scene">'+opts(c.scene)+'</select></td>'+
 '<td><input type="number" step="0.1" min="0" style="width:64px" data-i="'+i+'" data-f="fade" value="'+(c.fade<0?'':c.fade)+'"></td><td><input type="number" step="0.1" min="0" style="width:64px" data-i="'+i+'" data-f="delay" value="'+c.delay+'"></td>'+
 '<td><input type="checkbox" data-i="'+i+'" data-f="follow"'+(c.follow?' checked':'')+'> <input type="number" step="0.1" min="0" style="width:54px" data-i="'+i+'" data-f="followWait" value="'+c.followWait+'" title="wait (s)"></td>'+
 '<td><button class="bad" onclick="show.cues.splice('+i+',1);editingCues=true;renderCues()">x</button></td></tr>').join('')
 :'<tr><td colspan="6" class="mute">No cues. Record scenes first, then add cues that recall them.</td></tr>'}
$('cues').addEventListener('change',e=>{const i=e.target.dataset.i,f=e.target.dataset.f;if(i==null)return;editingCues=true;const c=show.cues[i];
 if(f=='follow')c.follow=e.target.checked;else if(f=='fade')c.fade=e.target.value===''?-1:+e.target.value;else c[f]=+e.target.value});
function addCue(){if(!show.scenes.length)return note('Record a scene first');show.cues.push({scene:show.scenes[0].id,name:'',fade:-1,delay:0,follow:false,followWait:0});editingCues=true;renderCues()}
function saveShow(){api('/api/show',show).then(()=>{editingCues=false;note('Cue list saved');loadShow()})}
async function scan(){note('Scanning... (lights pause for a few seconds)');const l=await (await fetch('/api/wifi/scan')).json();const s=$('ssid');const cur=s.value;
 s.innerHTML='<option value="">(none: access point only)</option>';for(const n of l)s.add(new Option(n.ssid+'  ('+n.rssi+' dBm'+(n.open?', open':'')+')',n.ssid,false,n.ssid==cur))}
function saveInput(){api('/api/config',{universe:+$('universe').value,startAddress:+$('startAddress').value,sacn:$('sacn').checked,artnet:$('artnet').checked,multicast:$('multicast').checked}).then(j=>note(j.restart?'Saved. Restarting...':'Saved'))}
function saveNet(){const b={name:$('name').value.trim().toLowerCase(),wifiSsid:$('ssid').value,forceAp:$('forceAp').checked};
 if($('wifiPass').value||b.wifiSsid!=cfg.wifiSsid)b.wifiPass=$('wifiPass').value;if($('apPass').value)b.apPass=$('apPass').value;
 api('/api/config',b).then(j=>note(j.restart?'Saved. Restarting: reconnect to '+b.name+'.local':'Saved'))}
function saveAdmin(){if(!$('adminPass').value)return note('Type a password first');api('/api/config',{adminPass:$('adminPass').value}).then(()=>{$('adminPass').value='';note('Password set: log in as "admin"');loadCfg()})}
function clearAdmin(){api('/api/config',{clearAdminPass:true}).then(()=>{note('Password removed');loadCfg()})}
async function showToken(){const r=await fetch('/api/token');if(r.ok)$('token').value=(await r.json()).token}
function newToken(){if(confirm('Make a new token? Companion buttons using the old one stop working.'))api('/api/token/new').then(j=>$('token').value=j.token)}
function rename(id){const f=cfg.fixtures.find(x=>x.id==id);const n=prompt('Name for light '+id+' (where is it?)',f.name);if(n==null)return;f.name=n.slice(0,32);api('/api/config',{fixtures:cfg.fixtures}).then(loadCfg)}
function forget(id){if(!confirm('Remove light '+id+' from this node? The bulb stays paired to the key; pair it again to add it back.'))return;
 api('/api/config',{fixtures:cfg.fixtures.filter(x=>x.id!=id)}).then(loadCfg)}
function park(id,p){p?api('/api/unpark/'+id):api('/api/park/'+id)}
$('pairBtn').onclick=()=>api('/api/pairing',{on:!st.pairing.on}).then(tick);
function tag(l){if(l.parked)return '<span class="tag park">parked</span>';if(!l.control)return '<span class="tag">holding</span>';
 if(l.control=='playback')return '<span class="tag">node</span>';return '<span class="tag net">'+esc(l.control)+'</span>'}
function renderLive(){const dragging=Date.now()-busy<1500||$('t-live').contains(document.activeElement)&&document.activeElement.tagName=='INPUT';
 if(!dragging||!$('live').children.length){
  $('allL').innerHTML=ctlRow('all',[255,255,255,255,0])+'<div class="row" style="margin-top:6px"><button onclick="on(\'all\',255)">On</button><button onclick="on(\'all\',0)">Off</button></div>';
  $('live').innerHTML=st.lights.length?st.lights.map(l=>{const v=l.out||[0,0,0,0,0];return '<div class="light"><div class="row" style="justify-content:space-between"><b>'+esc(l.name||('Light '+l.id))+'</b><span class="row">'+tag(l)+
  '<button onclick="api(\'/api/identify/'+l.id+'\')">Flash</button><button onclick="park('+l.id+','+!!l.parked+')">'+(l.parked?'Unpark':'Park')+'</button></span></div>'+ctlRow(l.parked?'park'+l.id:String(l.id),v)+'</div>'}).join('')
  :'<p class="mute">No lights yet: pair some in the Lights tab.</p>';
  if(document.activeElement!==$('master')){$('master').value=Math.round(st.master*100);$('masterV').textContent=Math.round(st.master*100)+'%'}}
 $('bo').className=st.blackout?'lit':'bad';$('bo').textContent=st.blackout?'Blackout ON':'Blackout';
 const nodeCtl=st.lights.filter(l=>l.control=='playback').length,net=st.lights.filter(l=>l.control&&l.control!='playback').length;
 $('ctl').textContent=net?net+' light(s) on the network':nodeCtl?'node in control':''}
async function tick(){try{st=await (await fetch('/api/status')).json();
 $('title').textContent=st.name;$('sub').textContent=(st.receiving?'receiving network data · ':'')+'AetherNode '+st.firmware;
 const net=st.mode=='access-point'?'Own access point':st.mode=='wifi'?'Wi-Fi '+esc(st.ssid)+' ('+st.rssi+' dBm)':st.mode=='ethernet'?'Ethernet':'Connecting...';
 const inp=st.receiving?'<span class="ok">receiving</span> ('+st.sacnPackets+' sACN, '+st.artnetPackets+' Art-Net)':'<span class="mute">no data</span>';
 $('status').innerHTML='<b>Network</b><span>'+net+'</span><b>Address</b><span>'+st.ip+'</span><b>Input</b><span>'+inp+'</span>'+
  '<b>Bluetooth</b><span>'+st.btSends+' sends, queue '+st.btQueue+'</span><b>Uptime</b><span>'+Math.floor(st.uptimeS/60)+' min</span><b>Free memory</b><span>'+Math.round(st.heap/1024)+' KB</span>';
 renderLive();
 const pb=st.playback;$('cueNow').textContent=pb.cue?'Cue '+pb.cue+' of '+pb.cues+(pb.cueName?' ('+pb.cueName+')':'')+(pb.waiting?', waiting for its delay':pb.fading?', fading':''):(pb.cues?'Ready: GO runs cue 1':'');
 document.querySelectorAll('#cues tr').forEach(r=>r.classList.toggle('cur',r.id=='cue'+(pb.cue-1)));
 $('pairBtn').textContent=st.pairing.on?'Stop pairing':'Start pairing';
 $('pairInfo').textContent=st.pairing.on?'Listening ('+Math.ceil(st.pairing.secondsLeft/60)+' min left)':'';
 $('seen').innerHTML=st.pairing.bulbs.length?'<p class="mute small">Bulbs heard: '+st.pairing.bulbs.map(b=>(b.light?'light '+b.light+(b.pairing?' (pairing...)':' (paired)'):'new')+' '+b.rssi+' dBm').join(', ')+'</p>':'';
 if(cfg&&st.configVersion!=window.cv){window.cv=st.configVersion;await loadCfg()}
 $('lights').innerHTML=st.lights.length?st.lights.map(l=>'<tr><td>'+l.id+'</td><td><a href="#" onclick="rename('+l.id+');return false">'+esc(l.name||'(name)')+'</a></td><td>'+l.address+'-'+l.last+
  '</td><td class="row" style="justify-content:flex-end"><button onclick="api(\'/api/identify/'+l.id+'\')">Flash</button><button class="bad" onclick="forget('+l.id+')">x</button></td></tr>').join('')
  :'<tr><td colspan="4" class="mute">No lights yet. Start pairing, then power on the bulbs.</td></tr>';
}catch(e){$('sub').textContent='Lost connection to the node...'}}
loadCfg().then(loadShow).then(tick);setInterval(tick,1000);
</script></body></html>)HTML";
