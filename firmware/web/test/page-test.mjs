// Checks the control page before it is gzipped into the firmware (CI runs this on every push):
//
//   1. Every script on the page, web/ota.js and the installer page parse. One apostrophe inside a
//      JS string has broken the page before: every node then serves a page whose script never
//      runs, and there is no control UI until a fixed build is uploaded.
//   2. The page's script runs against a stand-in for the browser and for the node, through the
//      paths that have gone wrong: saving the show from an out-of-date page, recording from a
//      member's page, the member's view of the leader's effects, the cluster chips, and losing
//      the node.
//
// It starts nothing and contacts nothing: fetch is a stub. Run it with: node firmware/web/test/page-test.mjs
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const web = path.join(here, '..');
const repo = path.join(web, '..', '..');
let failed = false;
const check = (name, ok, extra) => {
  console.log((ok ? 'ok    ' : 'FAIL  ') + name + (extra ? '  [' + extra + ']' : ''));
  if (!ok) failed = true;
};

// ---- 1. everything parses -----------------------------------------------------------------------
const blocks = file => [...fs.readFileSync(file, 'utf8').matchAll(/<script>([\s\S]*?)<\/script>/g)].map(m => m[1]);
const parses = (name, code) => {
  try {
    new vm.Script(code, { filename: name });
    return true;
  } catch (e) {
    console.log(String(e.stack).split('\n').slice(0, 6).join('\n'));
    return false;
  }
};
const pageBlocks = blocks(path.join(web, 'index.html'));
const ota = fs.readFileSync(path.join(web, 'ota.js'), 'utf8');
check('web/index.html has its scripts', pageBlocks.length >= 2, pageBlocks.length + ' blocks');
pageBlocks.forEach((b, i) => check('web/index.html script ' + (i + 1) + ' parses', parses('index.html#' + (i + 1), b)));

// T-04: an inline handler (onclick="...") built in script runs what is joined into it as script.
// esc() makes text safe in HTML, not in script inside an attribute, so a name joined in there is
// one quote away from running. Only an index (i, j, k) or an id (x.id, c.scene) may be joined into
// one; text goes in a data- attribute (escaped with esc()) that the handler reads.
{
  const safe = /^(?:[ijk]|[a-z]\w*\.(?:id|scene))$/;
  const bad = [];
  for (const code of pageBlocks.concat([ota]))
    for (const m of code.matchAll(/\bon[a-z]+=\\?"((?:[^"\\]|\\.)*)\\?"/g)) {
      for (const e of m[1].matchAll(/'\s*\+\s*(.+?)\s*\+\s*'/g)) if (!safe.test(e[1])) bad.push(e[1]);
      if (/\$\{/.test(m[1])) bad.push(m[1]);
    }
  check('inline handlers join in nothing but indexes and ids', bad.length == 0, bad.slice(0, 4).join(' | '));
}
check('web/ota.js parses', parses('ota.js', ota));
blocks(path.join(repo, 'installer', 'index.html')).forEach((b, i) => check('installer/index.html script ' + (i + 1) + ' parses', parses('installer#' + (i + 1), b)));
if (failed) process.exit(1);

// ---- 2. the page runs ---------------------------------------------------------------------------
// The page as scripts/web_page.py builds it: its own scripts, then ota.js
const js = pageBlocks.join('\n;\n') + '\n;\n' + ota;
const real = { setTimeout };

// A stand-in for any element: remembers what is set on it, and gives another stand-in for
// anything else asked of it
function stub() {
  const data = { style: {}, dataset: {}, value: '', innerHTML: '', textContent: '', hidden: true, files: [], options: [], checked: false,
    href: 'x%235b8cff', offsetWidth: 0, offsetParent: null, disabled: false, tagName: 'DIV', isConnected: true,
    classList: { toggle() {}, add() {}, remove() {}, contains: () => false },
    querySelectorAll: () => [], contains: () => false, getBoundingClientRect: () => ({ bottom: 0, left: 0 }) };
  return new Proxy(function () {}, {
    get(t, k) {
      if (k === Symbol.toPrimitive) return () => '';
      if (k === 'then') return undefined;
      if (!(k in data)) data[k] = stub();
      return data[k];
    },
    set(t, k, v) { data[k] = v; return true; },
    apply: () => stub(),
  });
}
const els = {};
const g = globalThis;
g.window = g;
g.document = { getElementById: id => els[id] || (els[id] = stub()), querySelectorAll: () => [], querySelector: () => stub(),
  addEventListener() {}, createElement: () => stub(), body: stub(), documentElement: stub(),
  activeElement: { closest: () => null, tagName: 'BODY' }, title: '' };
g.localStorage = {};
g.location = { hostname: 'node.test', reload() {} };
g.addEventListener = () => {};
g.getComputedStyle = () => ({ getPropertyValue: () => '#123456' });
g.innerWidth = 1200;
const timers = [];
g.setInterval = (fn, ms) => timers.push([fn, ms]);              // the page's timers are kept, and run by hand below
g.clearInterval = () => {};
g.setTimeout = (f, ms) => real.setTimeout(f, Math.min(ms || 0, 5));  // and its waits are short
g.WebSocket = class { close() {} };
g.XMLHttpRequest = class {};

// ---- the stand-in node
const leader = JSON.parse(fs.readFileSync(path.join(here, 'status.json'), 'utf8'));
const member = JSON.parse(JSON.stringify(leader));
{
  const c = member.cluster, lead = c.members[0];
  c.role = 'member';
  c.leader = lead.id;
  c.leaderName = lead.name;
  c.leaderIp = lead.ip;
  member.leaderExtras = false;  // a leader from before 0.19.19: it doesn't send its effects, submasters and parks
}
const node = {
  rev: 5,
  show: { scenes: [{ id: 1, name: 'A', fade: 2, lights: [[1, 255, 255, 0, 0, 0]] }], lists: [{ id: 1, name: 'Main', cues: [] }], schedule: [], powerUpScene: 0 },
  cfg: { name: leader.name, groups: [{ id: 1, name: 'Front', lights: [1, 2] }], fixtures: [], universe: 1, startAddress: 1, tz: 'UTC0', aputureSpeed: 15, bulbSpeed: 15, sendMs: 60, localPriority: 100 },
  status: leader, down: false, viaLeader: false, seq: 40, taken: null, posts: [], fixtureBodies: [], holdFixture: false, otaSeq: [], removeBodies: [],
  nodes: { self: { name: leader.name, fw: leader.firmware, cluster: 'main', board: 'esp32dev', ip: leader.ip, id: 'a' },
    nodes: [{ name: 'aethernode-0002', fw: '0.0.1 InDev', cluster: 'main', board: 'esp32dev', ip: '192.0.2.2', id: 'b', mode: 'wifi', rssi: -50, uptimeS: 5, lights: 2 }] },
};
const res = (status, body, headers = {}) => ({ ok: status >= 200 && status < 300, status, json: async () => body, headers: { get: k => headers[k] ?? null } });
g.fetch = async (u, o = {}) => {
  if (node.down) throw new Error('down');
  const post = o.method === 'POST', b = o.body ? JSON.parse(o.body) : null;
  if (post) node.posts.push(u);
  if (u.startsWith('/api/show')) {
    if (!post) return res(200, JSON.parse(JSON.stringify(node.show)), { 'X-Show-Version': String(node.rev) });
    const m = /base=(\d+)/.exec(u);
    if (m && +m[1] !== node.rev) return res(409, { error: 'the show was changed somewhere else since this page loaded it' });
    node.show = b;
    node.rev++;
    return res(200, { ok: true, showVersion: node.rev });
  }
  if (u === '/api/scene/record') {
    if (node.viaLeader) {
      // The leader records it and can't answer; the new show reaches this node a moment later.
      // `taken`: another page's look got that number first, so the leader recorded nothing.
      node.lastRecord = b;
      real.setTimeout(() => {
        if (node.taken) node.show.scenes.push({ id: b.id, name: node.taken, fade: 1, lights: [[1, 1, 1, 1, 1, 1]] });
        node.taken = null;
        const at = node.show.scenes.find(x => x.id == b.id);
        if (!at) node.show.scenes.push({ id: b.id, name: b.name, fade: b.fade, lights: [] });
        else if (!b.new) Object.assign(at, { name: b.name, fade: b.fade, lights: [] });  // as the leader does: without "new" a look with that number is replaced
        node.rev++;
      }, 8);
      return res(202, { ok: true, via: 'leader', seq: ++node.seq });  // (0.23.0: accepted, run on the leader)
    }
    if (b.new && node.show.scenes.some(x => x.id == b.id)) return res(409, { error: 'look ' + b.id + ' already exists' });
    let id = 1;
    while (node.show.scenes.some(x => x.id == id)) id++;
    node.show.scenes.push({ id, name: b.name || 'Scene ' + id, fade: b.fade, lights: [] });
    node.rev++;
    return res(200, { ok: true, id });
  }
  {
    // a look's name or fade, and nothing else
    const m = /^\/api\/scene\/(\d+)\/set$/.exec(u);
    if (m) {
      const at = node.show.scenes.find(x => x.id == m[1]);
      if (!at) return res(404, { error: 'no such look' });
      if (b.name) at.name = b.name;
      if (b.fade != null) at.fade = b.fade;
      node.rev++;
      return res(200, { ok: true });
    }
  }
  if (post && node.viaLeader && u === '/api/cue/go') return res(202, { ok: true, via: 'leader', seq: ++node.seq });
  if (u.startsWith('/api/fixture/')) {
    node.fixtureBodies.push(b);
    if (node.holdFixture) await new Promise(r => (node.release = r));  // a slow link: the answer waits
    return res(200, { ok: true });
  }
  if (u === '/api/config') return res(200, post ? { ok: true } : node.cfg);
  if (u === '/api/aputure/remove') {  // (0.24.0: 202 while the light is reset; force: removed now)
    node.removeBodies.push(b);
    return b.force ? res(200, { ok: true }) : res(202, { ok: true, resetting: true });
  }
  if (u === '/api/status') return res(200, node.status);
  if (u === '/api/nodes') return res(200, node.nodes);
  if (u === '/api/adopt') return res(200, node.adopt || { on: true, nearby: [] });
  if (u.endsWith('/api/ota') && node.otaSeq.length) {  // an install being followed, one answer per look
    const a = node.otaSeq.shift();
    if (a === 'down') throw new Error('restarting');
    return res(200, a);
  }
  if (u.endsWith('/api/ota')) return res(200, { state: 'up-to-date', current: '0.0.2', board: 'esp32dev', newer: false, latest: null });
  return res(200, { ok: true });
};

const wait = ms => new Promise(r => real.setTimeout(r, ms));
process.on('unhandledRejection', e => {
  console.log('FAIL  an error nothing caught:', (e && e.stack) || e);
  process.exit(1);
});
const run = code => vm.runInThisContext(code);
const flags = () => String(els.flags.innerHTML);

vm.runInThisContext(js, { filename: 'page.js' });
// what the page tells the operator, and its yes/no dialogs answered from a list
run('var __notes=[],__ask=[];note=t=>{__notes.push(t)};askBox=async(t,x,o)=>{if(o.input)return "Cue";const a=__ask.shift();__notes.push("ASK "+t+" -> "+a);return a};');
const notes = () => run('__notes.join(" | ")');
const clearNotes = () => run('__notes.length=0');
const paint = s => run('paint(' + JSON.stringify(s) + ')');
const clone = o => JSON.parse(JSON.stringify(o));

await wait(60);
check('loads the show and its revision', run('show.scenes.length==1&&showRev==5'));
check('paints the first status', run('st&&st.name') === leader.name);

// -- the leader's page: the network panel and the cluster chips
run('netOpen=true;checkFw()');
await wait(20);
await paint(leader);
check('a member on other firmware is flagged', flags().includes('Firmware differs'));
{
  // a leader taking new firmware is out of the cluster until it restarts, and says so
  const up = clone(leader);
  up.cluster.role = 'updating';
  await paint(up);
  check('a node taking new firmware shows Updating, not Leader', flags().includes('>Updating<') && !flags().includes('>Leader<'), flags().slice(0, 300));
  await paint(leader);
}
const v = leader.cluster.version;
run('lastPost=Date.now()');  // this page has just saved something
const moved = clone(leader);
moved.cluster.version = v + 1;
await paint(moved);
check('says the change is on its way', flags().includes('Sending to the other nodes'));
moved.cluster.members.forEach(m => (m.version = v + 1));
await paint(moved);
check('says when every member has it', flags().includes('Saved on all 3 nodes'));
moved.cluster.members[0].version = v;
moved.cluster.synced = false;  // as the node reports it: not every member holds this node's version
run('stepBad=Date.now()-7000');
await paint(moved);
check('names a member that stays behind', flags().includes(moved.cluster.members[0].name + ' out of step'));
moved.cluster.members[0].version = v + 2;  // and when it is this node that is behind, it says that
await paint(moved);
check('says when this node is the one behind', flags().includes('This node is catching up'));

// -- the show changes somewhere else
node.show.scenes.push({ id: 2, name: 'B', fade: 1, lights: [] });
node.rev = 6;
const newer = clone(leader);
newer.showVersion = 6;
await paint(newer);
await wait(20);
check('loads the show again when its revision changes', run('show.scenes.length==2&&showRev==6'));

node.show.scenes.push({ id: 3, name: 'C', fade: 1, lights: [] });
node.rev = 7;  // changed again, and this page hasn't heard yet
clearNotes();
run('listRename()');  // (the name typed is "Cue")
await wait(40);
check('a save from an out-of-date copy changes nothing', node.show.lists[0].name == 'Main' && node.show.scenes.length == 3, notes());
check('and the page loads the newest and says so', run('show.scenes.length==3&&showRev==7') && notes().includes('Not saved'));
clearNotes();
run('listRename()');
await wait(40);
check('the same change on the newest show is saved', node.show.lists[0].name == 'Cue' && run('showRev') == node.rev, notes());

// A-89: a look's fade and name go on their own, and leave unsaved cue edits unsaved
{
  run('CL().cues.push({scene:1,name:"trying",fade:-1,delay:0,follow:false,followWait:0});dirty(true)');
  const before = JSON.stringify(node.show.lists);
  node.posts.length = 0;
  clearNotes();
  run('sceneFade(1,9)');
  await wait(40);
  run('renameScene(1)');  // (the name typed is "Cue")
  await wait(40);
  check("a look's fade and name change only that look", node.show.scenes[0].fade == 9 && node.show.scenes[0].name == 'Cue' && !node.posts.some(u => u.startsWith('/api/show')), node.posts.join(' '));
  check('and unsaved cue edits stay unsaved, and still on the page', JSON.stringify(node.show.lists) == before && run('cuesDirty===true&&CL().cues.some(c=>c.name=="trying")'), notes());
  // A-90: a look deleted elsewhere takes its cues out of the unsaved lists too, as the node does
  node.show.scenes.push({ id: 12, name: 'Soon gone', fade: 1, lights: [] });
  node.rev++;
  await run('loadShow()');
  run('CL().cues.push({scene:12,name:"on 12",fade:-1,delay:0,follow:false,followWait:0})');
  node.show.scenes = node.show.scenes.filter(x => x.id != 12);
  node.rev++;
  await run('loadShow()');
  check('a cue on a look deleted elsewhere leaves the unsaved list', run('!CL().cues.some(c=>c.scene==12)&&CL().cues.some(c=>c.name=="trying")'));
  // A-91: with the order changed here, a cue number on screen is not the node's: the jump waits for Save
  run('addCue()');
  node.posts.length = 0;
  clearNotes();
  run('cueJump(0)');
  await wait(20);
  check('a cue number is not sent while the order on screen is unsaved', !node.posts.some(u => /\/cue\/\d+\/go/.test(u)) && notes().includes('Save the cue list first'), notes());
  run('__ask.length=0;saveShow()');
  await wait(60);
  run('cueJump(0)');
  await wait(20);
  check('and goes once it is saved', run('cuesDirty') === false && node.posts.some(u => u.endsWith('/cue/1/go')), node.posts.join(' '));
  // back to an empty cue list for the checks below
  node.show.lists[0].cues = [];
  node.rev++;
  await run('loadShow()');
}

// A-96: while a light's request waits on a slow link, two channels moved are both sent
{
  node.fixtureBodies.length = 0;
  node.holdFixture = true;
  run('push("Lt","/api/fixture/1",{dim:10})');
  await wait(5);
  run('push("Lt","/api/fixture/1",{dim:200});push("Lt","/api/fixture/1",{r:50,fade:0.1});push("Lt","/api/fixture/1",{r:60})');
  node.holdFixture = false;
  node.release();
  await wait(20);
  const last = node.fixtureBodies[node.fixtureBodies.length - 1] || {};
  check('a waiting Intensity is not lost when Red moves', node.fixtureBodies.length == 2 && last.dim == 200 && last.r == 60 && last.fade == 0.1, JSON.stringify(node.fixtureBodies));
  check('and the queue is empty after', run('!q.Lt'));
}

// A-97: the master follows the node while it still has the focus from a drag (a wheel tick then
// stepped from a level long gone), and not while it's held down
{
  const a0 = g.document.activeElement, m = clone(node.status);
  g.document.activeElement = els.master;
  m.master = 0.2;
  run('dragging=null');
  await paint(m);
  check('the master follows the node with the focus still on it', String(els.master.value) == '20', String(els.master.value));
  run('dragging=$("master")');
  m.master = 0.6;
  await paint(m);
  check('but not while it is held', String(els.master.value) == '20', String(els.master.value));
  run('dragging=null');
  g.document.activeElement = a0;
  await paint(node.status);
}

// A-56: an install whose "restarting" the page missed (a slow link) is still an install
{
  const dl = { state: 'downloading', current: '0.0.2 InDev', done: 500, total: 1000 };
  node.otaSeq = [dl, 'down', 'down', { state: 'idle', current: '0.0.3 InDev' }];
  const got = await run('otaInstallOn("","n","0.0.3 InDev",()=>{})');
  check('a node back on the new version after a missed "restarting" counts as installed', got === '', String(got));
  node.otaSeq = [dl, { state: 'idle', current: '0.0.2 InDev' }];
  const bad = await run('otaInstallOn("","n","0.0.3 InDev",()=>{})');
  check('one still on the old version does not', bad === 'idle', String(bad));
  node.otaSeq = [{ state: 'up-to-date', current: '0.0.3 InDev' }];
  check('and one that already ran it says so', (await run('otaInstallOn("","n","0.0.3 InDev",()=>{})')) === 'same');
  node.otaSeq = [];
}

// A-99: a status frame that changes nothing leaves the buttons alone
{
  run('html($("fxList"),"<button>Stop</button>")');
  els.fxList.innerHTML = 'untouched';
  run('html($("fxList"),"<button>Stop</button>")');
  check('markup that has not changed is not written again', String(els.fxList.innerHTML) == 'untouched');
  run('html($("fxList"),"<button>Stop 2</button>")');
  check('and markup that has is', String(els.fxList.innerHTML) == '<button>Stop 2</button>');
}

run('CL().cues.push({scene:1,name:"mine",fade:-1,delay:0,follow:false,followWait:0});dirty(true)');
node.show.lists[0].name = 'Theirs';
node.show.scenes.push({ id: 4, name: 'D', fade: 1, lights: [] });
node.rev++;
run('loadShow()');
await wait(30);
check('unsaved cue edits survive a reload, and the clash is flagged', run('showClash===true&&show.scenes.length==4&&CL().cues.length==1'));
clearNotes();
run('__ask.push(false,true);saveShow()');  // "load the newest?" no; "save mine over it?" yes
await wait(60);
check('Save asks, and Save mine keeps my cues and their looks', node.show.lists[0].cues.length == 1 && node.show.scenes.length == 4 && run('cuesDirty===false'), notes());

// a look recorded elsewhere while cue edits are unsaved: nobody touched the lists, so Save just saves
run('CL().cues.push({scene:1,name:"again",fade:-1,delay:0,follow:false,followWait:0});dirty(true)');
node.show.scenes.push({ id: 9, name: 'Elsewhere', fade: 1, lights: [] });
node.rev++;
clearNotes();
run('__ask.length=0;saveShow()');
await wait(80);
check('a look recorded elsewhere does not get in the way of saving cues',
  node.show.lists[0].cues.length == 2 && node.show.scenes.some(x => x.id == 9) && !notes().includes('ASK') && run('cuesDirty===false'), notes());

clearNotes();
run('record()');
await wait(40);
check('records a look on the leader', notes().includes('Recorded look 5'), notes());

// -- a member's page
node.status = member;
node.viaLeader = true;
member.showVersion = node.rev;
await paint(member);
check('a member knows control goes to the leader', run('viaLeader()') === true);
check('Stop all is offered when the leader does not say what runs', String(els.fxStopAll.style.display) === '');
const withFx = clone(member);
withFx.leaderExtras = true;
withFx.effects = [{ id: 3, type: 'chase', lights: [], lightsCut: true, period: 2, size: 255, spread: 255 }];
withFx.groupMasters = [{ id: 1, level: 77 }];
await paint(withFx);
check("the leader's effect is listed with its Stop", String(els.fxList.innerHTML).includes('fxStop(3)') && String(els.fxList.innerHTML).includes('its lights'));
clearNotes();
run('record()');
await wait(900);
check('records a look from a member', notes().includes('Recorded look 6') && node.show.scenes.some(x => x.id == 6), notes());
node.taken = 'Somebody else';
clearNotes();
run('record()');
await wait(1800);
check('a number another page took is not reported as recorded',
  notes().includes('Recorded look 8') && node.show.scenes.find(x => x.id == 7).name == 'Somebody else', notes());
check("and that page's look is left as it was (the record is sent as a new look)",
  node.lastRecord.new == 1 && node.show.scenes.find(x => x.id == 7).lights.length == 1);
clearNotes();
run('recordCue()');
await wait(900);
check('records a cue from a member', notes().includes('Recorded cue'), notes());
{
  // A-62: what the leader answered to a command passed on from here: a refusal, or no answer
  clearNotes();
  const go = await run('api("/api/cue/go",{})');
  const refused = clone(member);
  refused.cluster.results = [{ seq: go.seq, code: 409 }];
  await paint(refused);
  check('a command the leader refused is reported', notes().includes('The leader refused that (409)'), notes());
  clearNotes();
  const go2 = await run('api("/api/cue/go",{})');
  const lost = clone(refused);
  lost.cluster.results.push({ seq: go2.seq, code: 0 });
  await paint(lost);
  check("and one it never answered, once", notes().includes("didn't answer") && !notes().includes('refused'), notes());
  clearNotes();
  const done = clone(lost);
  done.cluster.results.push({ seq: go2.seq + 1, code: 200 });
  await paint(done);
  check('an answer that worked adds nothing', !notes(), notes());
  const other = clone(member);
  other.cluster.otherFirmware = [{ id: '246f28000030', name: 'stage-left', format: 4 }];
  other.cluster.yielding = true;
  await paint(other);
  check('a member on firmware this node cannot talk to is flagged', flags().includes('Needs the same firmware') && flags().includes('stage-left'), flags().slice(0, 400));
  await paint(member);
}

// -- one tap is not enough for what can't be undone (Clear all sits beside Blackout)
const posted = start => node.posts.some(u => u.startsWith(start));
node.posts.length = 0;
clearNotes();
run('__ask.push(false);clearLocal()');
await wait(20);
check('Clear all asks first, and does nothing on Cancel', notes().includes('ASK Clear all?') && !posted('/api/release'), notes());
run('__ask.push(true);clearLocal()');
await wait(20);
check('and clears on yes', posted('/api/release'));
node.posts.length = 0;
run('__ask.push(false);restartNode()');
await wait(20);
run('__ask.push(false);clearAdmin()');
await wait(20);
check('Restart and Remove password ask first too',
  notes().includes('ASK Restart this node?') && notes().includes('ASK Remove the admin password?') && !posted('/api/reboot') && !posted('/api/config'), notes());

// -- a light that was removed is not selected any more, and Clear sel names only lights that exist
{
  const have = leader.lights.map(l => l.id), gone = Math.max(...have) + 40;
  run('st=' + JSON.stringify(leader) + ';sel=new Set([' + have[0] + ',' + gone + ']);');
  node.posts.length = 0;
  run('clearProg(true)');
  await wait(20);
  const sent = node.posts.find(u => u.startsWith('/api/programmer/clear')) || '';
  check('Clear sel leaves out a light that is no longer there', /lights=\d+$/.test(sent) && sent.endsWith('lights=' + have[0]), sent);
  run('cardIds="";renderCards()');
  check('and the list of lights drops it from the selection', run('[...sel].join()') === String(have[0]), run('[...sel].join()'));
}

// -- an Aputure light being removed stays until it answers its reset (A-137)
{
  const s = clone(leader), ap = s.lights.find(l => l.type == 'aputure');
  s.aputure.removing = [{ id: ap.id, state: 'resetting' }];
  run('st=' + JSON.stringify(s) + ';lightsKey="";renderLights()');
  const h1 = String(els.lights.innerHTML);
  check('an Aputure light being removed says it is resetting', h1.includes('Resetting...') && !h1.includes('forget(' + ap.id + ')'), h1.slice(0, 300));
  s.aputure.removing = [{ id: ap.id, state: 'no answer' }];
  run('st=' + JSON.stringify(s) + ';renderLights()');
  const h2 = String(els.lights.innerHTML);
  check('and offers Remove anyway when it did not answer', h2.includes('forgetAnyway(' + ap.id + ')') && h2.includes('No answer'));
  clearNotes();
  node.removeBodies.length = 0;
  run('__ask.push(true);forget(' + ap.id + ')');
  await wait(20);
  check('Remove says the light leaves once it answers', notes().includes('Resetting light ' + ap.id) && node.removeBodies.length == 1 && !node.removeBodies[0].force, notes());
  run('__ask.push(true);forgetAnyway(' + ap.id + ')');
  await wait(20);
  check('Remove anyway asks, then forces it', notes().includes('ASK Remove light ' + ap.id + ' anyway?') && node.removeBodies.length == 2 && node.removeBodies[1].force == 1, JSON.stringify(node.removeBodies));
}

// -- Space is GO on the Cues tab, whatever button was clicked last
{
  const q0 = g.document.querySelector, a0 = g.document.activeElement;
  g.document.querySelector = q => (q === 'dialog[open]' ? null : q0(q));
  const cues = g.document.getElementById('t-cues'), c0 = cues.classList;
  cues.classList = { contains: () => true, toggle() {}, add() {}, remove() {} };
  const space = (el, tabbed) => { g.document.activeElement = el; return run('tabbed=' + tabbed + ';spaceIsGo({code:"Space"})'); };
  check('Space is GO after a click on a button (it used to press that button again)', space({ tagName: 'BUTTON' }, false) === true);
  check('and with nothing focused, or a fader that was dragged', space({ tagName: 'BODY' }, false) === true && space({ tagName: 'INPUT', type: 'range' }, false) === true);
  check('a field being typed in keeps Space', space({ tagName: 'INPUT', type: 'text' }, false) === false && space({ tagName: 'SELECT' }, false) === false);
  check('so does a button reached with Tab', space({ tagName: 'BUTTON' }, true) === false && space({ tagName: 'BODY' }, true) === true);
  check('and other keys are left alone', run('tabbed=false;spaceIsGo({code:"Enter"})') === false);
  g.document.querySelector = () => ({});  // a dialog is open
  check('an open dialog keeps Space for its own buttons', space({ tagName: 'BUTTON' }, false) === false);
  cues.classList = c0;
  g.document.querySelector = q0;
  g.document.activeElement = a0;
  run('tabbed=false');
}

// -- A-44: a new node another device is passing itself off as can't be adopted from the page
{
  node.adopt = { on: true, nearby: [
    { id: '1c8f572e6e7c', name: 'aethernode-6e7c', board: 'esp32dev', fw: '0.22.2 InDev', code: '123456' },
    { id: '1c8f572e9999', name: 'aethernode-6e7c', board: 'esp32dev', fw: '0.22.2 InDev', code: '123456', clash: true } ] };
  run('loadAdopt()');
  await wait(30);
  const h = String(els.adoptBox.innerHTML);
  check('a new node is offered for adopting', (h.match(/data-act="adopt"/g) || []).length == 1, h.slice(0, 300));
  check('one marked as two answering has no Adopt button, and says why', h.includes('Two answering'));
  node.adopt = null;
}

// -- the node goes away
node.down = true;
// (the live connection is open and has said nothing for 8 s: the page's own once-a-second timer
// has to notice, drop it and ask the node directly)
run('lastFrame=Date.now()-8000;wsOk=true;ws={close(){}}');
const watch = timers.filter(t => t[1] == 1000 && String(t[0]).includes('wsDrop'));
check('the page has its once-a-second watch on the live connection', watch.length == 1);
watch.forEach(t => t[0]());
await wait(30);
check('says so when the node has gone', run('lost') === true && els.lostBar.hidden === false, String(els.lostBar.textContent));
node.down = false;
run('tick()');
await wait(30);
check('and clears when it answers again', run('lost') === false && els.lostBar.hidden === true);

console.log(failed ? '\nSome checks failed.' : '\nAll page checks passed.');
process.exit(failed ? 1 : 0);
