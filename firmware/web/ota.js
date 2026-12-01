// ---- Updates (Setup > System > Updates): this page reads the update feed and installs from it ----
// Kept out of index.html; scripts/web_page.py adds it to the page after the main script, so it
// uses that script's helpers ($, ask, askText, note, esc, sleep, sendFw, waitHealthy, fwAuth, st, cfg).
//
// Since 0.26.0 the browser does the fetching (O-04): it reads the feed (latest.json), downloads the
// file for each node's board, checks its size and sha256 against the feed, and uploads it the way
// Update does with a file you chose. The node downloads nothing: its HTTPS client took about 13%
// of the flash and 40 KB of memory while it ran. So the phone or laptop this page is on needs the
// internet as well as the nodes. The node still checks the upload (its board, and a trial: a
// firmware that doesn't come up properly is rolled back).
(()=>{
// -- The feed's rules (the node's own reader until 0.26.0), also used by the page checks
const F={};
F.MAXFEED=16384;F.MAXIMG=4194304;F.MAXNOTES=40;
// "0.16.0", "v0.16.0", "0.16.0 InDev", "0.11.0-Alpha" -> {n:[0,16,0],stage}, or null
F.ver=t=>{const m=/^ *[vV]?(\d+)\.(\d+)\.(\d+)(?:[ -]+([A-Za-z0-9]{1,16}))? *$/.exec(String(t==null?'':t));if(!m)return null;
 const n=[+m[1],+m[2],+m[3]];return n.some(x=>x>65535)?null:{n,stage:m[4]||''}};
// The numbers first; for the same numbers InDev < Alpha < Beta < a full release (unknown = InDev)
F.rank=s=>{s=s.toLowerCase();return !s?3:s=='beta'?2:s=='alpha'?1:0};
F.cmp=(a,b)=>{for(let i=0;i<3;i++)if(a.n[i]!=b.n[i])return a.n[i]<b.n[i]?-1:1;const x=F.rank(a.stage),y=F.rank(b.stage);return x==y?0:x<y?-1:1};
F.str=v=>v.n.join('.')+(v.stage?' '+v.stage:'');
F.https=u=>{u=String(u);if(u.length>255||!/^https:\/\/[^\/?#]/.test(u))return false;for(const c of u){const k=c.charCodeAt(0);if(k<=32||k>=127||c=='"'||c=='\\')return false}return true};
// A file's url from the feed against the feed's own: absolute as is, "/path" on its host, else next to it. '' unless https.
F.url=(feed,ref)=>{if(!ref||!F.https(feed))return '';if(ref.includes('://'))return F.https(ref)?ref:'';
 let out;try{out=new URL(ref,feed.split(/[?#]/)[0]).href}catch(e){return ''}return F.https(out)?out:''};
// Parses and checks the feed's text; throws what's wrong
F.parse=text=>{if(text.length>F.MAXFEED)throw new Error('the feed is too long');let o;try{o=JSON.parse(text)}catch(e){throw new Error("the feed isn't valid JSON")}
 if(!o||typeof o!='object'||Array.isArray(o))throw new Error("the feed isn't valid JSON");
 if(o.aethernode!==1)throw new Error('not an AetherNode feed (or a newer format)');
 const v=F.ver(String(o.version==null?'':o.version)+(o.stage?' '+o.stage:''));if(!v||typeof o.version!='string')throw new Error("the feed's version isn't valid");
 const notes=(typeof o.notes=='string'?[o.notes]:Array.isArray(o.notes)?o.notes.filter(n=>typeof n=='string'):[]).slice(0,F.MAXNOTES).map(n=>n.slice(0,300));
 const b=o.boards,boards={};if(!b||typeof b!='object'||Array.isArray(b)||!Object.keys(b).length)throw new Error('the feed lists no boards');
 for(const k of Object.keys(b)){const e=b[k];if(!k||k.length>24||!e||typeof e!='object')throw new Error('the feed has a bad board entry');
  if(typeof e.url!='string'||!e.url||e.url.length>255)throw new Error(k+': no firmware url');
  if(typeof e.size!='number'||!Number.isInteger(e.size))throw new Error(k+': no size');
  if(e.size<1||e.size>F.MAXIMG)throw new Error(k+': size out of range');
  if(typeof e.sha256!='string'||!/^[0-9a-fA-F]{64}$/.test(e.sha256))throw new Error(k+': sha256 must be 64 hex characters');
  boards[k]={url:e.url,size:e.size,sha256:e.sha256.toLowerCase()}}
 return{version:v,date:typeof o.date=='string'?o.date.slice(0,32):'',notes,boards}};
// SHA-256 of a Uint8Array, as lowercase hex. (crypto.subtle is only there on https pages, and the
// node's page is http.) The constants are the first 32 bits of the primes' roots' fractions.
F.sha256=data=>{const K=[],H=[];for(let c=2,n=0;n<64;c++){let p=true;for(let d=2;d*d<=c;d++)if(c%d==0){p=false;break}
  if(p){if(n<8)H[n]=Math.pow(c,1/2)%1*4294967296|0;K[n++]=Math.pow(c,1/3)%1*4294967296|0}}
 const l=data.length,nb=(l+72)>>6<<6,m=new Uint8Array(nb),dv=new DataView(m.buffer),w=new Int32Array(64);
 m.set(data);m[l]=128;dv.setUint32(nb-8,Math.floor(l/536870912));dv.setUint32(nb-4,l*8>>>0);
 for(let o=0;o<nb;o+=64){for(let i=0;i<16;i++)w[i]=dv.getInt32(o+i*4);
  for(let i=16;i<64;i++){const x=w[i-15],y=w[i-2];w[i]=w[i-16]+((x>>>7|x<<25)^(x>>>18|x<<14)^x>>>3)+w[i-7]+((y>>>17|y<<15)^(y>>>19|y<<13)^y>>>10)|0}
  let[a,b,c,d,e,f,g,h]=H;
  for(let i=0;i<64;i++){const t1=h+((e>>>6|e<<26)^(e>>>11|e<<21)^(e>>>25|e<<7))+(e&f^~e&g)+K[i]+w[i]|0,t2=((a>>>2|a<<30)^(a>>>13|a<<19)^(a>>>22|a<<10))+(a&b^a&c^b&c)|0;
   h=g;g=f;f=e;e=d+t1|0;d=c;c=b;b=a;a=t1+t2|0}
  const s=[a,b,c,d,e,f,g,h];for(let i=0;i<8;i++)H[i]=H[i]+s[i]|0}
 return H.map(x=>(x>>>0).toString(16).padStart(8,'0')).join('')};
window.otaFeed=F;

// -- The panel
const fw=$('fwNow').closest('.pn'),pn=document.createElement('div');pn.className='pn';pn.dataset.sec='system';
pn.innerHTML='<div class="ph"><h2>Updates</h2><span class="sp"></span><span class="chip" id="otaChip"></span></div><div class="kv" id="otaKv"></div><div id="otaNotes"></div>'+
 '<div class="acts"><button class="btn" id="otaChk">Check for updates</button><button class="btn pri" id="otaInst" style="display:none">Install</button><button class="btn" id="otaAll" style="display:none" title="This page sends it to each member in turn, the leader last">Install on every member</button></div>'+
 '<div class="prog" id="otaBar"><i></i></div><div class="box" id="otaMsg" style="display:none"></div>'+
 '<label class="f" style="margin-top:16px">Update feed</label><div class="row"><input id="otaFeed" class="grow" maxlength="255" placeholder="https://.../latest.json (empty: never look)"><button class="btn" id="otaFeedSave">Save</button></div>'+
 '<label class="ck"><input type="checkbox" id="otaAuto"> Look for updates when this page opens (and every 6 hours while it stays open)</label>'+
 '<p class="tips"><b>Check for updates</b> reads the feed from this phone or laptop, so it needs the internet as well as the nodes. <b>Install</b> downloads the firmware here, checks its size and sha256 against the feed, and sends it to the node, which restarts into it on trial: if it doesn\'t come up properly three times running, the node goes back to the firmware it has now. In a cluster <b>Install on every member</b> sends it to each member in turn, the leader last. The nodes never fetch anything themselves. The feed and the setting above are shared by the whole cluster.</p>';
fw.parentNode.insertBefore(pn,fw);pn.style.display=fw.style.display;
const flag=document.createElement('button');flag.className='chip warn';flag.id='otaFlag';flag.style.display='none';flag.title='A newer firmware is out: Setup > System';
$('flags').after(flag);flag.onclick=()=>{openTab('setup');setupSec('system');pn.scrollIntoView({behavior:'smooth'})};
let feed=null,feedUrl='',checkedAt=0,err='',busy=false,self=null;const imgs={};  // board -> File, checked
const msg=(t,bad)=>{const b=$('otaMsg');b.style.display=t?'block':'none';b.textContent=t||'';b.style.borderColor=bad?'var(--bad)':''};
const bar=f=>{const b=$('otaBar');b.style.display=f==null?'none':'block';b.firstChild.style.width=Math.round((f||0)*100)+'%'};
const MB=n=>(n/1048576).toFixed(2)+' MB';
const leads=()=>st&&st.cluster&&st.cluster.leader==st.cluster.self;
// Is the feed's version newer than a node's firmware ("0.25.0 InDev")?
const newerThan=fwLabel=>{const v=F.ver(fwLabel);return !!(feed&&v&&F.cmp(feed.version,v)>0)};
function render(){const mine=st&&st.firmware,board=self&&self.board,img=feed&&board&&feed.boards[board],nw=!!(img&&newerThan(mine));
 const S=busy?['acc','installing']:err?['bad','failed']:!feed?['','']:!img?['warn','not for this board']:nw?['warn','update available']:['ok','up to date'];
 $('otaChip').className='chip '+S[0];$('otaChip').textContent=S[1];
 $('otaKv').innerHTML='<b>Running</b><span class="num">v'+esc(mine||'?')+(board?' · '+esc(board):'')+'</span>'+(feed?'<b>Newest</b><span class="num">v'+esc(F.str(feed.version))+(feed.date?' · '+esc(feed.date):'')+(img?' · '+MB(img.size):'')+' <span class="faint small">checked '+upFor(Math.round((Date.now()-checkedAt)/1000))+' ago</span></span>':'');
 $('otaNotes').innerHTML=nw&&feed.notes.length?'<ul class="small" style="margin:8px 0 0 18px;padding:0">'+feed.notes.map(n=>'<li>'+esc(n)+'</li>').join('')+'</ul>':'';
 $('otaInst').style.display=nw&&!busy?'':'none';$('otaAll').style.display=feed&&!busy&&leads()&&st.cluster.members.length?'':'none';
 flag.style.display=nw?'':'none';flag.textContent=nw?'v'+feed.version.n.join('.')+' is out':'';
 if(cfg&&document.activeElement!=$('otaFeed'))$('otaFeed').value=cfg.otaFeed||'';if(cfg)$('otaAuto').checked=!!cfg.otaAutoCheck}
// Reads the feed; '' or what went wrong
async function check(){const u=cfg&&cfg.otaFeed;if(!u)return err='no update feed is set (below)';
 if(!self)try{self=(await (await fetch('/api/nodes',{cache:'no-store'})).json()).self}catch(e){}
 let text;try{const r=await fetchT(u,15000);if(!r.ok)throw new Error('the feed answered '+r.status);text=await r.text()}
 catch(e){return err="couldn't read the feed from this device ("+(e.message||e)+"). It needs the internet as well as the nodes"}
 try{feed=F.parse(text);feedUrl=u;checkedAt=Date.now();err='';for(const k in imgs)delete imgs[k];return ''}catch(e){return err=e.message}}
// The checked file for a board: downloaded once, kept for the other nodes on that board
async function image(board,show){if(imgs[board])return imgs[board];const b=feed.boards[board];if(!b)throw new Error('the feed has no firmware for '+board);
 const url=F.url(feedUrl,b.url);if(!url)throw new Error("the feed's firmware address isn't https: "+b.url);
 let r;try{r=await fetch(url,{cache:'no-store'})}catch(e){throw new Error("couldn't download the firmware ("+(e.message||e)+')')}
 if(!r.ok)throw new Error("couldn't download the firmware: the server answered "+r.status);
 const buf=new Uint8Array(b.size);let got=0;
 if(r.body&&r.body.getReader){const rd=r.body.getReader();for(;;){const{done,value}=await rd.read();if(done)break;
   if(got+value.length>b.size){rd.cancel();throw new Error('the download is bigger than the feed says')}buf.set(value,got);got+=value.length;show('downloading '+Math.round(got/b.size*100)+'% of '+MB(b.size),got/b.size)}}
 else{const all=new Uint8Array(await r.arrayBuffer());if(all.length>b.size)throw new Error('the download is bigger than the feed says');buf.set(all);got=all.length}
 if(got!=b.size)throw new Error('the download ended after '+got+' of '+b.size+' bytes');
 const sha=F.sha256(buf);if(sha!=b.sha256)throw new Error("the download's sha256 doesn't match the feed ("+sha+')');
 return imgs[board]=new File([buf],'aethernode-'+feed.version.n.join('.')+'-'+board+'-ota.bin')}
// Installs the feed's firmware on one node: '' once it took the file (it restarts into it), 'same'
// if it already runs it (or newer), else what went wrong. A 401 asks for that node's password.
async function installOn(base,n,show){if(!newerThan(n.fw))return 'same';let f;try{f=await image(n.board,show)}catch(e){return e.message}
 for(;;){let r;try{r=await sendFw(base,f,p=>show('sending '+Math.round(p*100)+'%',p))}catch(e){return "didn't answer"}
  if(r.status==401||r.status==403){const pw=await askText(n.name+' needs the admin password','',{text:'Used for this update only.',password:true,max:64});if(pw==null)return 'stopped: no password';fwAuth='Basic '+btoa('admin:'+pw);continue}
  return r.status==200?'':r.j.error||'error '+r.status}}
window.otaInstallOn=installOn;window.otaCheck=check;  // (for the page checks)
$('otaChk').onclick=async()=>{msg('Reading the feed...');const e=await check();render();if(e)return msg(e,true);
 const img=self&&feed.boards[self.board];msg(!img?'The feed has no firmware for this board ('+(self?self.board:'?')+').':newerThan(st.firmware)?'':'This node runs the newest firmware.',!img)};
$('otaInst').onclick=async()=>{if(!feed||!self)return;const v=F.str(feed.version);
 if(!await ask('Install v'+v+'?','This device downloads it ('+MB(feed.boards[self.board].size)+'), checks it and sends it to the node, which restarts into it. Lights hold their look meanwhile. If it doesn\'t start properly, the node goes back to v'+st.firmware+' by itself.',{ok:'Install'}))return;
 busy=true;render();try{const bad=await installOn('',{...self,fw:st.firmware,name:st.name},(t,f)=>{msg('This node: '+t);bar(f)});bar(null);
  if(bad==='same')return msg('This node already runs v'+v+'.');if(bad)return msg('Not installed: '+bad,true);
  msg('Restarting into v'+v+'...');reloadWhenBack('Firmware installed. The node is restarting: this page reloads when it is back.')}finally{busy=false;render()}};
$('otaAll').onclick=async()=>{const c=st.cluster;if(!feed||!c)return;const v=F.str(feed.version);let d;try{d=await (await fetch('/api/nodes',{cache:'no-store'})).json()}catch(e){return note("Couldn't list the nodes")}
 const mem=d.nodes.filter(n=>n.cluster&&n.cluster==d.self.cluster),total=mem.length+1,unseen=c.members.length-mem.length,no=mem.filter(n=>!feed.boards[n.board]);
 if(!await ask('Install v'+v+' on all '+total+' members?','One at a time, this device sends each member the firmware for its board; it restarts and must pass its health check (a minute, on the network) before the next one starts. This node, the leader, goes last. It stops at the first member that fails, leaving the rest as they were.'+(unseen>0?' '+unseen+' member'+(unseen==1?' is':'s are')+' not on the Nodes list (not reachable from this page) and will be left out.':'')+(no.length?' The feed has nothing for '+no.map(n=>n.name).join(', ')+'.':''),{ok:'Install on every member'}))return;
 busy=true;render();
 try{for(let i=0;i<mem.length;i++){const n=mem[i],base='http://'+n.ip,step=n.name+' ('+(i+1)+' of '+total+'): ';
   const bad=await installOn(base,n,(t,f)=>{msg(step+t);bar(f)});bar(null);
   if(bad==='same'){msg(step+'already on v'+v);continue}
   if(bad)return msg('Stopped: '+step+bad+'. It and the rest are unchanged.',true);
   const h=await waitHealthy(base,step.slice(0,-2));if(h)return msg('Stopped: '+n.name+' '+h+'. The rest are unchanged.',true)}
  const bad=await installOn('',{...d.self,fw:st.firmware,name:st.name},(t,f)=>{msg('This node ('+total+' of '+total+'): '+t);bar(f)});bar(null);
  if(bad==='same')return msg('Every member runs v'+v+'.');if(bad)return msg('The other members are updated. This node: '+bad,true);
  msg('The other members are updated. This node is restarting...');reloadWhenBack('Firmware installed. The node is restarting: this page reloads when it is back.')}finally{busy=false;render()}};
$('otaFeedSave').onclick=()=>{const v=$('otaFeed').value.trim();if(v&&!F.https(v))return note('The feed must be an https:// address');saveCfg({otaFeed:v}).then(render)};
$('otaAuto').onchange=()=>saveCfg({otaAutoCheck:$('otaAuto').checked}).then(render);
// With the setting on: once the first status and settings are in, then every 6 hours. Off, the
// page only reads the feed when Check for updates is pressed.
const auto=async()=>{if(!busy&&cfg&&cfg.otaAutoCheck&&cfg.otaFeed&&Date.now()-checkedAt>21600000){await check();render()}};
const first=setInterval(()=>{if(st&&cfg){clearInterval(first);render();auto()}},1000);
setInterval(auto,600000);setInterval(()=>{if(!busy&&pn.offsetParent)render()},4000);
})();
