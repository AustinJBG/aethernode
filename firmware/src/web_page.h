// The setup page: plain HTML and JavaScript, no external files, laid out for a phone first.
#pragma once

#include <pgmspace.h>

static const char kSetupPage[] PROGMEM = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>AetherNode</title>
<style>
:root{color-scheme:light dark;--bg:#f6f6f4;--card:#fff;--ink:#1d1d1b;--mute:#6b6b66;--line:#ddddd8;--acc:#2f6fdb;--ok:#1f8a4c;--warn:#b25b00}
@media(prefers-color-scheme:dark){:root{--bg:#141413;--card:#1f1f1d;--ink:#eeeeea;--mute:#a3a39c;--line:#353532;--acc:#6d9cf0;--ok:#4cc07f;--warn:#e39a4a}}
*{box-sizing:border-box}body{margin:0;font:15px/1.45 system-ui,sans-serif;background:var(--bg);color:var(--ink)}
header{padding:16px 16px 4px}h1{font-size:20px;margin:0}header p{margin:2px 0 0;color:var(--mute)}
main{padding:8px 12px 40px;max-width:640px;margin:auto}
section{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:14px;margin:10px 0}
h2{font-size:15px;margin:0 0 10px}.row{display:flex;gap:8px;align-items:center;flex-wrap:wrap}
label{display:block;margin:8px 0 3px;color:var(--mute);font-size:13px}
input,select{width:100%;padding:9px;border:1px solid var(--line);border-radius:7px;background:var(--bg);color:var(--ink);font:inherit}
input[type=checkbox]{width:auto}
button{padding:9px 14px;border-radius:7px;border:1px solid var(--line);background:var(--bg);color:var(--ink);font:inherit;cursor:pointer}
button.pri{background:var(--acc);border-color:var(--acc);color:#fff}
table{width:100%;border-collapse:collapse}td,th{padding:6px 4px;border-bottom:1px solid var(--line);text-align:left;font-size:14px}
th{color:var(--mute);font-weight:500}.mute{color:var(--mute)}.ok{color:var(--ok)}.warn{color:var(--warn)}
.kv{display:grid;grid-template-columns:auto 1fr;gap:3px 12px;font-size:14px}.kv b{font-weight:500;color:var(--mute)}
#msg{position:fixed;left:12px;right:12px;bottom:12px;max-width:620px;margin:auto;padding:10px 14px;border-radius:8px;background:var(--ink);color:var(--bg);display:none}
</style></head><body>
<header><h1 id="title">AetherNode</h1><p id="sub">Loading...</p></header>
<main>
<section><h2>Status</h2><div class="kv" id="status"></div></section>

<section><h2>Lights</h2>
<div class="row"><button class="pri" id="pairBtn">Start pairing</button><span id="pairInfo" class="mute"></span></div>
<p class="mute" style="font-size:13px">Pairing mode pairs every new bulb that's powered on nearby and gives it the next light number and DMX address. The BOOT button does the same.</p>
<div id="seen"></div>
<table><thead><tr><th>Light</th><th>Name</th><th>Address</th><th>Control</th><th></th></tr></thead><tbody id="lights"></tbody></table>
</section>

<section><h2>Input</h2>
<div class="row"><div style="flex:1"><label>Universe</label><input id="universe" type="number" min="1" max="63999"></div>
<div style="flex:1"><label>First address</label><input id="startAddress" type="number" min="1" max="512"></div></div>
<label><input type="checkbox" id="sacn"> sACN (E1.31)</label>
<label><input type="checkbox" id="artnet"> Art-Net</label>
<label><input type="checkbox" id="multicast"> sACN multicast (wired networks only)</label>
<p><button class="pri" onclick="saveInput()">Save input</button></p>
</section>

<section><h2>Network</h2>
<label>Node name (also <span id="mdns"></span>)</label><input id="name">
<label>Wi-Fi network</label><div class="row"><select id="ssid" style="flex:1"></select><button onclick="scan()">Scan</button></div>
<label>Wi-Fi password <span id="passSet" class="mute"></span></label><input id="wifiPass" type="password" placeholder="leave blank to keep">
<label>Access-point password (8+ characters)</label><input id="apPass" type="password" placeholder="leave blank to keep">
<label><input type="checkbox" id="forceAp"> Always start the access point</label>
<p class="mute" style="font-size:13px">Saving network settings restarts the node.</p>
<p><button class="pri" onclick="saveNet()">Save and restart</button></p>
</section>

<section><h2>Security</h2>
<label>Admin password <span id="adminSet" class="mute"></span></label><input id="adminPass" type="password" placeholder="leave blank to keep">
<p class="row"><button class="pri" onclick="saveAdmin()">Save password</button><button onclick="clearAdmin()">Remove password</button></p>
<p class="mute" style="font-size:13px">Mesh key: <span id="keySet"></span>. It's never shown here.</p>
</section>

<section><h2>System</h2><p class="row"><button onclick="post('/api/reboot',{}).then(()=>note('Restarting...'))">Restart</button></p></section>
</main><div id="msg"></div>
<script>
const $=id=>document.getElementById(id);let cfg=null;
function note(t){const m=$('msg');m.textContent=t;m.style.display='block';clearTimeout(note.t);note.t=setTimeout(()=>m.style.display='none',3500)}
function esc(s){return String(s).replace(/[&<>"]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]))}
async function post(u,b){const r=await fetch(u,{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(b)});
 const j=await r.json().catch(()=>({}));if(!r.ok){note(j.error||('Error '+r.status));throw new Error(j.error)}return j}
async function loadCfg(){cfg=await (await fetch('/api/config')).json();
 $('universe').value=cfg.universe;$('startAddress').value=cfg.startAddress;$('sacn').checked=cfg.sacn;$('artnet').checked=cfg.artnet;
 $('multicast').checked=cfg.multicast;$('name').value=cfg.name;$('mdns').textContent=cfg.name+'.local';$('forceAp').checked=cfg.forceAp;
 $('passSet').textContent=cfg.wifiPassSet?'(set)':'';$('adminSet').textContent=cfg.adminPassSet?'(set)':'(none)';
 $('keySet').textContent=cfg.meshKeySet?'set':'NOT SET (lights can\'t be controlled or paired)';
 const s=$('ssid');if(!s.options.length){s.innerHTML='<option value="">(none: access point only)</option>';if(cfg.wifiSsid)s.add(new Option(cfg.wifiSsid,cfg.wifiSsid,true,true))}}
async function scan(){note('Scanning... (lights pause for a few seconds)');const l=await (await fetch('/api/wifi/scan')).json();const s=$('ssid');const cur=s.value;
 s.innerHTML='<option value="">(none: access point only)</option>';for(const n of l)s.add(new Option(n.ssid+'  ('+n.rssi+' dBm'+(n.open?', open':'')+')',n.ssid,false,n.ssid==cur))}
function saveInput(){post('/api/config',{universe:+$('universe').value,startAddress:+$('startAddress').value,sacn:$('sacn').checked,artnet:$('artnet').checked,multicast:$('multicast').checked}).then(()=>{note('Saved');loadCfg()})}
function saveNet(){const b={name:$('name').value.trim().toLowerCase(),wifiSsid:$('ssid').value,forceAp:$('forceAp').checked};
 if($('wifiPass').value||b.wifiSsid!=cfg.wifiSsid)b.wifiPass=$('wifiPass').value;if($('apPass').value)b.apPass=$('apPass').value;
 post('/api/config',b).then(j=>note(j.restart?'Saved. Restarting: reconnect to '+b.name+'.local':'Saved'))}
function saveAdmin(){if(!$('adminPass').value)return note('Type a password first');post('/api/config',{adminPass:$('adminPass').value}).then(()=>{$('adminPass').value='';note('Password set: log in as "admin"');loadCfg()})}
function clearAdmin(){post('/api/config',{clearAdminPass:true}).then(()=>{note('Password removed');loadCfg()})}
function identify(id){post('/api/identify',{id}).then(()=>note('Light '+id+' flashing white for 5 s'))}
function rename(id){const f=cfg.fixtures.find(x=>x.id==id);const n=prompt('Name for light '+id+' (where is it?)',f.name);if(n==null)return;f.name=n.slice(0,32);post('/api/config',{fixtures:cfg.fixtures}).then(loadCfg)}
function forget(id){if(!confirm('Remove light '+id+' from this node? The bulb stays paired to the key; pair it again to add it back.'))return;
 post('/api/config',{fixtures:cfg.fixtures.filter(x=>x.id!=id)}).then(loadCfg)}
$('pairBtn').onclick=()=>post('/api/pairing',{on:!window.pairOn}).then(tick);
async function tick(){try{const s=await (await fetch('/api/status')).json();
 $('title').textContent=s.name;$('sub').textContent='AetherNode '+s.firmware;
 const net=s.mode=='access-point'?'Own access point':s.mode=='wifi'?'Wi-Fi '+esc(s.ssid)+' ('+s.rssi+' dBm)':s.mode=='ethernet'?'Ethernet':'Connecting...';
 const inp=s.receiving?'<span class="ok">receiving</span> ('+s.sacnPackets+' sACN, '+s.artnetPackets+' Art-Net)':'<span class="mute">no data</span>';
 $('status').innerHTML='<b>Network</b><span>'+net+'</span><b>Address</b><span>'+s.ip+'</span><b>Input</b><span>'+inp+'</span>'+
  '<b>Bluetooth</b><span>'+s.btSends+' sends, queue '+s.btQueue+'</span><b>Uptime</b><span>'+Math.floor(s.uptimeS/60)+' min</span><b>Free memory</b><span>'+Math.round(s.heap/1024)+' KB</span>';
 window.pairOn=s.pairing.on;$('pairBtn').textContent=s.pairing.on?'Stop pairing':'Start pairing';
 $('pairInfo').textContent=s.pairing.on?'Listening ('+Math.ceil(s.pairing.secondsLeft/60)+' min left)':'';
 $('seen').innerHTML=s.pairing.bulbs.length?'<p class="mute" style="font-size:13px">Bulbs heard: '+s.pairing.bulbs.map(b=>(b.light?'light '+b.light+(b.pairing?' (pairing...)':' (paired)'):'new')+' '+b.rssi+' dBm').join(', ')+'</p>':'';
 if(cfg&&s.configVersion!=window.cv){window.cv=s.configVersion;await loadCfg()}
 $('lights').innerHTML=s.lights.length?s.lights.map(l=>'<tr><td>'+l.id+'</td><td><a href="#" onclick="rename('+l.id+');return false">'+esc(l.name||'(name)')+'</a></td><td>'+l.address+'-'+l.last+
  '</td><td class="mute">'+esc(l.control||'-')+'</td><td class="row"><button onclick="identify('+l.id+')">Flash</button><button onclick="forget('+l.id+')">x</button></td></tr>').join('')
  :'<tr><td colspan="5" class="mute">No lights yet. Start pairing, then power on the bulbs.</td></tr>';
}catch(e){$('sub').textContent='Lost connection to the node...'}}
loadCfg().then(tick);setInterval(tick,1500);
</script></body></html>)HTML";
