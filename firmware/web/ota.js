// ---- Pull updates (Setup > System > Updates): check the feed, install, install on every member ----
// Kept out of index.html; scripts/web_page.py adds it to the page after the main script, so it
// uses that script's helpers ($, api, ask, askText, note, esc, sleep, waitHealthy, fwAuth, st, cfg).
(()=>{
const fw=$('fwNow').closest('.pn'),pn=document.createElement('div');pn.className='pn';pn.dataset.sec='system';
pn.innerHTML='<div class="ph"><h2>Updates</h2><span class="sp"></span><span class="chip" id="otaChip"></span></div><div class="kv" id="otaKv"></div><div id="otaNotes"></div>'+
 '<div class="acts"><button class="btn" id="otaChk">Check for updates</button><button class="btn pri" id="otaInst" style="display:none">Install</button><button class="btn" id="otaAll" style="display:none" title="Each member downloads it from the feed itself, one at a time; this node (the leader) goes last">Install on every member</button></div>'+
 '<div class="prog" id="otaBar"><i></i></div><div class="box" id="otaMsg" style="display:none"></div>'+
 '<label class="f" style="margin-top:16px">Update feed</label><div class="row"><input id="otaFeed" class="grow" maxlength="255" placeholder="https://.../latest.json (empty: never look)"><button class="btn" id="otaFeedSave">Save</button></div>'+
 '<label class="ck"><input type="checkbox" id="otaAuto"> Check once a day, at night and never during a show (tells you here; never installs by itself)</label>'+
 '<p class="tips"><b>Check for updates</b> asks the feed for the newest firmware. <b>Install</b> downloads it straight to this node over HTTPS, checks its size and sha256 against the feed, and restarts into it on trial: if it doesn\'t come up properly three times running, the node goes back to the firmware it has now. In a cluster the leader checks, and <b>Install on every member</b> has each member download it in turn, the leader last. The feed and the daily check are shared by the whole cluster.</p>';
fw.parentNode.insertBefore(pn,fw);pn.style.display=fw.style.display;
const flag=document.createElement('button');flag.className='chip warn';flag.id='otaFlag';flag.style.display='none';flag.title='A newer firmware is out: Setup > System';
$('flags').after(flag);flag.onclick=()=>{openTab('setup');setupSec('system');pn.scrollIntoView({behavior:'smooth'})};
let ota=null,busy=false;
const msg=(t,bad)=>{const b=$('otaMsg');b.style.display=t?'block':'none';b.textContent=t||'';b.style.borderColor=bad?'var(--bad)':''};
const bar=f=>{const b=$('otaBar');b.style.display=f==null?'none':'block';b.firstChild.style.width=Math.round((f||0)*100)+'%'};
const leads=()=>st&&st.cluster&&st.cluster.leader==st.cluster.self;
const MB=n=>(n/1048576).toFixed(2)+' MB';
function render(j){ota=j;const L=j.latest,S={'up-to-date':['ok','up to date'],available:['warn','update available'],failed:['bad','failed'],checking:['','checking'],downloading:['acc','downloading'],restarting:['acc','restarting']}[j.state]||['',''];
 $('otaChip').className='chip '+S[0];$('otaChip').textContent=S[1];
 $('otaKv').innerHTML='<b>Running</b><span class="num">v'+esc(j.current)+' · '+esc(j.board)+'</span>'+(L?'<b>Newest</b><span class="num">v'+esc(L.version)+(L.date?' · '+esc(L.date):'')+(L.size?' · '+MB(L.size):'')+' <span class="faint small">checked '+upFor(j.checkedS)+' ago</span></span>':'');
 $('otaNotes').innerHTML=L&&j.newer&&L.notes.length?'<ul class="small" style="margin:8px 0 0 18px;padding:0">'+L.notes.map(n=>'<li>'+esc(n)+'</li>').join('')+'</ul>':'';
 $('otaInst').style.display=j.newer&&!busy?'':'none';$('otaAll').style.display=j.newer&&!busy&&leads()&&st.cluster.members.length?'':'none';
 if(!busy){if(j.error)msg(j.error,true);bar(j.state=='downloading'?j.done/j.total:null)}
 flag.style.display=j.newer||lead?'':'none';flag.textContent=j.newer?'v'+(L?L.version.split(' ')[0]:'')+' is out':lead;
 if(cfg&&document.activeElement!=$('otaFeed'))$('otaFeed').value=cfg.otaFeed||'';if(cfg)$('otaAuto').checked=!!cfg.otaAutoCheck}
async function load(base=''){const r=await fetchT(base+'/api/ota',5000);return r.json()}
let lead='';  // what the leader says is out (a member does not ask the feed: the leader does, for the cluster)
async function refresh(){try{render(await load())}catch(e){}
 try{const c=st&&st.cluster;if(c&&c.up&&c.role=='member'&&c.leaderIp){const j=await load('http://'+c.leaderIp);lead=j.newer&&j.latest?'v'+j.latest.version.split(' ')[0]+' is out':''}else lead='';if(ota)render(ota)}catch(e){}}
// (the first look at the leader has to wait for the first status, which says who leads)
const firstStatus=setInterval(()=>{if(st){clearInterval(firstStatus);refresh()}},1000);
// (sent as JSON: a node only takes a change from another node's page when it couldn't have been a form on someone else's)
async function post(base,path){const r=await fetch(base+path,{method:'POST',headers:Object.assign({'Content-Type':'application/json'},fwAuth?{Authorization:fwAuth}:{}),body:'{}'});let j={};try{j=await r.json()}catch(e){}return{status:r.status,j}}
// Asks a node to install, follows its download; '' when it's restarting into the new one (or is back
// running it), 'same' if it already ran it, else what went wrong. The node says "restarting" for a few
// seconds only: a page that missed it (a slow link) used to report "Not installed: idle" for a node
// that had updated, and Install on every member stopped there.
async function installOn(base,name,v,show){for(;;){let r;try{r=await post(base,'/api/ota/install?version='+encodeURIComponent(v))}catch(e){return "didn't answer"}
  if(r.status==401||r.status==403){const pw=await askText(name+' needs the admin password','',{text:'Used for this update only.',password:true,max:64});if(pw==null)return 'stopped: no password';fwAuth='Basic '+btoa('admin:'+pw);continue}
  if(r.status!=200)return r.j.error||'error '+r.status;break}
 const runs=j=>String(j.current||'').split(' ')[0]==String(v).split(' ')[0];
 let lost=0,began=false;for(;;){await sleep(1500);let j;try{j=await load(base);lost=0}catch(e){began=true;if(++lost>40)return "stopped answering while it installed";continue}
  if(j.state=='checking')show('checking the feed...');
  else if(j.state=='downloading'){began=true;show('downloading '+Math.round(j.done/j.total*100)+'% of '+MB(j.total),j.done/j.total)}
  else if(j.state=='restarting')return '';
  else if(runs(j))return began?'':'same';  // back already, on the new one
  else if(j.state=='up-to-date')return 'same';
  else return j.error||j.state}}
$('otaChk').onclick=async()=>{const r=await post('','/api/ota/check').catch(()=>null);if(!r)return note('No answer');if(r.status!=200)return msg(r.j.error||'error '+r.status,true);
 msg('Checking...');for(let i=0;i<30;i++){await sleep(1000);const j=await load().catch(()=>null);if(j&&j.state!='checking'){render(j);if(j.state=='up-to-date')msg(j.error||'This node runs the newest firmware.',!!j.error);return}}};
$('otaInst').onclick=async()=>{const L=ota&&ota.latest;if(!L)return;
 if(!await ask('Install v'+L.version+'?','Downloads '+MB(L.size||0)+' from the feed, checks it and restarts the node into it. Lights hold their look meanwhile. If it doesn\'t start properly, the node goes back to v'+ota.current+' by itself.',{ok:'Install'}))return;
 busy=true;try{const bad=await installOn('',st.name,L.version,(t,f)=>{msg('This node: '+t);bar(f)});bar(null);
  if(bad==='same')return msg('This node already runs v'+L.version+'.');if(bad)return msg('Not installed: '+bad,true);
  msg('Restarting into v'+L.version+'...');const h=await waitHealthy('','This node');msg(h?'This node '+h+'.':'Updated. Reloading...',!!h);if(!h)setTimeout(()=>location.reload(),1500)}finally{busy=false}};
$('otaAll').onclick=async()=>{const L=ota&&ota.latest,c=st.cluster;if(!L||!c)return;let d;try{d=await (await fetch('/api/nodes',{cache:'no-store'})).json()}catch(e){return note("Couldn't list the nodes")}
 const mem=d.nodes.filter(n=>n.cluster&&n.cluster==d.self.cluster),total=mem.length+1,unseen=c.members.length-mem.length;
 if(!await ask('Install v'+L.version+' on all '+total+' members?','One at a time, each member downloads it from the feed, restarts and must pass its health check (a minute, on the network) before the next one starts. This node, the leader, goes last. It stops at the first member that fails, leaving the rest as they were.'+(unseen>0?' '+unseen+' member'+(unseen==1?' is':'s are')+' not on the Nodes list (not reachable from this page) and will be left out.':''),{ok:'Install on every member'}))return;
 busy=true;$('otaAll').style.display=$('otaInst').style.display='none';
 try{for(let i=0;i<mem.length;i++){const n=mem[i],base='http://'+n.ip,step=n.name+' ('+(i+1)+' of '+total+'): ';
   const bad=await installOn(base,n.name,L.version,(t,f)=>{msg(step+t);bar(f)});bar(null);
   if(bad==='same'){msg(step+'already on v'+L.version);continue}
   if(bad)return msg('Stopped: '+step+bad+'. It and the rest are unchanged.',true);
   const h=await waitHealthy(base,step.slice(0,-2));if(h)return msg('Stopped: '+n.name+' '+h+'. The rest are unchanged.',true)}
  const bad=await installOn('',st.name,L.version,(t,f)=>{msg('This node ('+total+' of '+total+'): '+t);bar(f)});bar(null);
  if(bad==='same')return msg('Every member runs v'+L.version+'.');if(bad)return msg('The other members are updated. This node: '+bad,true);
  msg('The other members are updated. This node is restarting...');const h=await waitHealthy('','This node');msg(h?'This node '+h+'.':'All updated. Reloading...',!!h);if(!h)setTimeout(()=>location.reload(),1500)}finally{busy=false}};
$('otaFeedSave').onclick=()=>{const v=$('otaFeed').value.trim();if(v&&!v.startsWith('https://'))return note('The feed must be an https:// address');saveCfg({otaFeed:v}).then(refresh)};
$('otaAuto').onchange=()=>saveCfg({otaAutoCheck:$('otaAuto').checked}).then(refresh);
// Every 4 s while the panel is open; every 5 min otherwise, for the header's "is out" flag
window.otaInstallOn=installOn;  // (for the page checks)
refresh();setInterval(()=>{if(!busy&&pn.offsetParent)refresh()},4000);setInterval(()=>{if(!busy&&!pn.offsetParent)refresh()},300000);
})();
