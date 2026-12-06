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
import crypto from 'node:crypto';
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
// The node serves the scripts without their whole-line // comments (scripts/web_page.py's
// drop_comment_lines, 0.32.0). That is safe while no string or template runs over a line end, so
// a line starting with // is always a comment: no backtick, no line ending in a backslash, and the
// scripts as served parse. The rest of this test runs them as served.
const dropCommentLines = code => code.split('\n').filter(l => !l.trimStart().startsWith('//')).join('\n');
{
  const all = pageBlocks.concat([ota]);
  check('no template literals (a // line inside one would be cut out)', all.every(c => !c.includes('`')));
  check('no line ends in a backslash (a string carried on)', all.every(c => !/\\\r?$/m.test(c)));
  all.forEach((b, i) => check('script ' + (i + 1) + ' parses without its comment lines', parses('served#' + (i + 1), dropCommentLines(b))));
}
if (failed) process.exit(1);

// ---- 2. the page runs ---------------------------------------------------------------------------
// The page as scripts/web_page.py builds it: its own scripts, then ota.js, without their comment lines
const js = pageBlocks.map(dropCommentLines).join('\n;\n') + '\n;\n' + dropCommentLines(ota);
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
  status: leader, down: false, viaLeader: false, seq: 40, taken: null, posts: [], fixtureBodies: [], holdFixture: false, removeBodies: [],
  nodes: { self: { name: leader.name, fw: leader.firmware, cluster: 'main', board: 'esp32dev', ip: leader.ip, id: 'a' },
    nodes: [{ name: 'aethernode-0002', fw: '0.0.1 InDev', cluster: 'main', board: 'esp32dev', ip: '192.0.2.2', id: 'b', mode: 'wifi', rssi: -50, uptimeS: 5, lights: 2 }] },
};
const res = (status, body, headers = {}) => ({ ok: status >= 200 && status < 300, status, json: async () => body, headers: { get: k => headers[k] ?? null } });
g.fetch = async (u, o = {}) => {
  if (node.down) throw new Error('down');
  const post = o.method === 'POST', b = o.body ? JSON.parse(o.body) : null;
  if (post) node.posts.push(u);
  // 0.31.0: a node with a password (node.pass) answers its login, and refuses a change without it
  if (node.pass && u === '/api/login') return b.password === node.pass ? res(200, { ok: true, session: node.session }) : res(401, { error: 'wrong password' });
  if (node.pass && post) {
    const a = (o.headers || {}).Authorization;
    node.authSeen.push(u + ' ' + (a || '-'));
    if (a !== 'Bearer ' + node.session) return res(401, { error: 'log in with the admin password' });
  }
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
      if (b.number) {  // 0.30.0: a new number, and the cues follow
        if (node.show.scenes.some(x => x.id == b.number)) return res(409, { error: 'another scene has that number' });
        node.show.lists.forEach(l => l.cues.forEach(c => { if (c.scene == at.id) c.scene = b.number; }));
        at.id = b.number;
        node.show.scenes.sort((x, y) => x.id - y.id);
      }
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
  if (u === '/api/config') {
    if (post) (node.cfgBodies = node.cfgBodies || []).push(b);
    return res(200, post ? { ok: true } : node.cfg);
  }
  if (u === '/api/aputure/remove') {  // (0.24.0: 202 while the light is reset; force: removed now)
    node.removeBodies.push(b);
    return b.force ? res(200, { ok: true }) : res(202, { ok: true, resetting: true });
  }
  if (u.startsWith('http://')) {  // the node at another address (a Wi-Fi join): answers only once it is "reachable"
    if (node.reach && node.reach.has(new URL(u).host)) return res(200, {});
    throw new Error('unreachable');
  }
  if (u === '/api/wifi/join') { node.joinBody = b; return res(200, { ok: true, joining: true }); }
  if (u === '/api/status') return res(200, node.status);
  if (u === '/api/events') { node.eventAsks = (node.eventAsks || 0) + 1; return res(200, { events: [{ agoS: 60, at: 0, level: 2, text: 'aethernode-0002 restarted: crash' }], count: node.status.eventCount, lastCrash: 'In loop at 0x400d1234' }); }
  if (u === '/api/nodes') return res(200, node.nodes);
  if (u === '/api/adopt') return res(200, node.adopt || { on: true, nearby: [] });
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

const posted = start => node.posts.some(u => u.startsWith(start));
// A-89: a look's fade and name go on their own, and leave unsaved cue edits unsaved
{
  run('CL().cues.push({scene:1,name:"trying",fade:-1,delay:0,follow:false,followWait:0});dirty(true)');
  const before = JSON.stringify(node.show.lists);
  node.posts.length = 0;
  clearNotes();
  run('sceneFade(1,9)');
  await wait(40);
  run('$("askN").value=1;editScene(1)');  // (the name typed is "Cue"; the number stays)
  await wait(40);
  check("a look's fade and name change only that look", node.show.scenes[0].fade == 9 && node.show.scenes[0].name == 'Cue' && !node.posts.some(u => u.startsWith('/api/show')), node.posts.join(' '));
  check('and unsaved cue edits stay unsaved, and still on the page', JSON.stringify(node.show.lists) == before && run('cuesDirty===true&&CL().cues.some(c=>c.name=="trying")'), notes());
  // 0.30.0: the number changes in the same dialog, and a number in use is refused on the page
  node.posts.length = 0;
  clearNotes();
  node.show.scenes.push({ id: 5, name: 'Five', fade: 0, lights: [] });
  node.rev++;
  await run('loadShow()');
  run('$("askN").value=5;editScene(1)');
  await wait(40);
  check('a scene number in use is refused, and nothing is sent', !node.posts.length && notes().includes('Scene 5 already exists'), notes());
  run('$("askN").value=7;editScene(1)');
  await wait(60);
  check('a new number is saved', node.show.scenes.some(x => x.id == 7 && x.name == 'Cue') && !node.show.scenes.some(x => x.id == 1) && run('show.scenes.some(x=>x.id==7)'), node.posts.join(' '));
  run('$("askN").value=1;editScene(7)');
  await wait(60);
  node.show.scenes = node.show.scenes.filter(x => x.id != 5);
  node.rev++;
  await run('loadShow()');
  check('and back again', node.show.scenes[0].id == 1, JSON.stringify(node.show.scenes.map(x => x.id)));
  // 0.30.0: RELEASE on the cuelist on screen
  node.posts.length = 0;
  run('cueRel()');
  await wait(20);
  check('RELEASE releases the cuelist on screen', posted('/api/list/1/release'), node.posts.join(' '));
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
  check('a cue number is not sent while the order on screen is unsaved', !node.posts.some(u => /\/cue\/\d+\/go/.test(u)) && notes().includes('Save the cuelist first'), notes());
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

// O-04 (0.26.0): the page reads the update feed, downloads and checks the file, and uploads it.
// These are the node's old feed tests (test_ota, test_feed_file), now against the page's reader.
{
  const F = run('otaFeed');
  const V = t => F.ver(t);
  // versions
  const v = V('v1.2.3 InDev');
  check('a version reads its numbers and stage', v && v.n.join() == '1,2,3' && v.stage == 'InDev');
  check('with a dash, spaces round it, or no stage', V('0.11.0-Alpha').stage == 'Alpha' && F.str(V(' 0.16.0 InDev ')) == '0.16.0 InDev' && V('0.16.0').stage === '');
  const notV = ['', '0.16', '0.16.', 'a.b.c', '0.16.0x', '0.16.0 In Dev', '99999.0.0', '0..1', '0.1.2 <b>'].filter(t => V(t));
  check('and anything else is not a version', !notV.length, notV.join(' | '));
  const gt = (a, b) => F.cmp(V(a), V(b)) > 0;
  check('versions compare by number, not text', gt('0.17.0 InDev', '0.16.0 InDev') && gt('0.10.0', '0.9.2') && gt('1.0.0', '0.99.99') && gt('0.16.1', '0.16.0') && !gt('0.16.0 InDev', '0.17.0 InDev'));
  check('then InDev < Alpha < Beta < a release, an unknown stage as InDev', gt('0.11.0 Alpha', '0.11.0 InDev') && gt('0.11.0 Beta', '0.11.0 Alpha') && gt('0.11.0', '0.11.0 Beta') &&
    F.cmp(V('0.11.0 Nightly'), V('0.11.0 InDev')) == 0 && F.cmp(V('0.16.0 InDev'), V('v0.16.0 indev')) == 0 && gt('0.12.0 InDev', '0.11.0'));
  // addresses
  const feedUrl = 'https://h.example/fw/latest.json?x=1';
  check('a file next to the feed, on its host, or elsewhere', F.url(feedUrl, 'a.bin') == 'https://h.example/fw/a.bin' && F.url(feedUrl, '/other/a.bin') == 'https://h.example/other/a.bin' &&
    F.url(feedUrl, 'https://cdn.example/a.bin') == 'https://cdn.example/a.bin' && F.url('https://h.example', 'a.bin') == 'https://h.example/a.bin');
  check('never over http', F.url(feedUrl, 'http://h.example/a.bin') === '' && F.url('http://h.example/latest.json', 'a.bin') === '' && F.url(feedUrl, '') === '');
  check('the feed setting must be https with a host', F.https('https://nas.example:8443/a/latest.json') && !F.https('http://nas.local/l.json') && !F.https('https://') && !F.https('https:///x') && !F.https('https://a b/x'));
  // the feed
  const SHA = '00112233445566778899aabbccddeeff00112233445566778899AABBCCDDEEFF';
  const bd = (name, url = 'a.bin', size = '1234567', sha = SHA) => '"' + name + '":{"url":"' + url + '","size":' + size + ',"sha256":"' + sha + '"}';
  const feedJ = boards => '{"aethernode":1,"version":"0.17.0","stage":"InDev","date":"2026-11-28","notes":["Added: x","Fixed: y"],"boards":{' + boards + '}}';
  const f = F.parse(feedJ(bd('esp32dev') + ',' + bd('wt32-eth01', 'https://x.example/e.bin', '99')));
  check('a feed reads', F.str(f.version) == '0.17.0 InDev' && f.date == '2026-11-28' && f.notes.length == 2 && f.boards.esp32dev.size == 1234567 &&
    f.boards.esp32dev.sha256 == SHA.toLowerCase() && f.boards['wt32-eth01'].size == 99 && !f.boards.esp32s3);
  const one = F.parse('{"aethernode":1,"version":"1.0.0","notes":"Big one","boards":{' + bd('esp32dev') + '}}');
  check('notes as one string; no stage is a release', F.str(one.version) == '1.0.0' && one.notes.length == 1);
  const many = F.parse('{"aethernode":1,"version":"0.17.0","notes":[' + Array.from({ length: 100 }, (_, i) => '"' + 'n'.repeat(i == 0 ? 400 : 1) + '"').join(',') + '],"boards":{' + bd('esp32dev') + '}}');
  check('at most 40 notes of 300 characters', many.notes.length == 40 && many.notes[0].length == 300);
  const bad = [['not json', 'not JSON'], ['[1,2]', 'an array'], ['{"version":"0.17.0","boards":{' + bd('esp32dev') + '}}', 'no marker'],
    ['{"aethernode":2,"version":"0.17.0","boards":{' + bd('esp32dev') + '}}', 'a newer format'], ['{"aethernode":1,"version":"seventeen","boards":{' + bd('esp32dev') + '}}', 'a bad version'],
    [feedJ(''), 'no boards'], [feedJ(bd('esp32dev', '')), 'no url'], [feedJ(bd('esp32dev', 'a.bin', '0')), 'size 0'], [feedJ(bd('esp32dev', 'a.bin', '-5')), 'negative'],
    [feedJ(bd('esp32dev', 'a.bin', '"12"')), 'size as text'], [feedJ(bd('esp32dev', 'a.bin', '99999999')), 'too big'], [feedJ(bd('esp32dev', 'a.bin', '10', 'abc')), 'short sha256'],
    [feedJ(bd('esp32dev', 'a.bin', '10', 'zz' + SHA.slice(2))), 'sha256 not hex'], [feedJ(bd('esp32dev') + ',"wt32-eth01":{"url":"b.bin"}'), 'one bad board'], [' '.repeat(16385), 'too long']];
  const passed = bad.filter(([t]) => { try { F.parse(t); return true } catch (e) { return !e.message } }).map(x => x[1]);
  check('and a bad feed is refused, saying why', !passed.length, passed.join(', '));
  // the sha256 the page computes (the node's page is http, where crypto.subtle isn't there)
  const off = [0, 1, 3, 55, 56, 63, 64, 65, 119, 120, 1000, 100003].filter(n => { const b = crypto.randomBytes(n); return F.sha256(new Uint8Array(b)) != crypto.createHash('sha256').update(b).digest('hex') });
  check('the page computes sha256 right, at every padding edge', !off.length, off.join(','));

  // Installing: the feed and the file from a stand-in host, the upload to the stand-in node
  const bin = new Uint8Array(crypto.randomBytes(3000)), served = { feed: '', bin, down: false }, uploads = [], got = [];
  const hex = b => crypto.createHash('sha256').update(b).digest('hex');
  const feedFor = (sha = hex(bin), size = bin.length) => '{"aethernode":1,"version":"9.0.0","stage":"InDev","notes":["Fixed: z"],"boards":{"esp32dev":{"url":"x.bin","size":' + size + ',"sha256":"' + sha + '"}}}';
  const f0 = g.fetch, x0 = g.XMLHttpRequest;
  g.fetch = async (u, o) => {
    if (!String(u).startsWith('https://')) return f0(u, o);
    got.push(u);
    if (served.down) throw new TypeError('Failed to fetch');
    if (u.endsWith('latest.json')) return { ok: true, status: 200, text: async () => served.feed };
    if (u == 'https://feed.test/fw/x.bin') return new Response(served.bin);  // (read as a stream, as a browser does)
    return { ok: false, status: 404 };
  };
  g.XMLHttpRequest = class {
    constructor() { this.upload = {}; }
    open(m, u) { this.u = u; }
    setRequestHeader() {}
    send(fd) { const file = fd.get('firmware'); file.arrayBuffer().then(a => { uploads.push({ u: this.u, bytes: new Uint8Array(a) }); this.status = 200; this.responseText = '{"ok":true}'; this.onload(); }); }
  };
  run('cfg=cfg||{};cfg.otaFeed="https://feed.test/fw/latest.json"');
  const n = '{name:"n",board:"esp32dev",fw:"0.25.0 InDev"}';
  served.feed = feedFor();
  const e1 = await run('otaCheck()');
  const r1 = await run('otaInstallOn("",' + n + ',()=>{})');
  check('the page reads the feed, downloads the file and sends it to the node', e1 === '' && r1 === '' && uploads.length == 1 && uploads[0].u == '/api/update' && hex(uploads[0].bytes) == hex(bin), [e1, r1, uploads.length].join(' | '));
  const r2 = await run('otaInstallOn("http://192.0.2.2",{name:"m",board:"esp32dev",fw:"0.1.0 InDev"},()=>{})');
  check('a second node on that board gets the same file, downloaded once', r2 === '' && uploads.length == 2 && uploads[1].u == 'http://192.0.2.2/api/update' && got.filter(u => u.endsWith('x.bin')).length == 1, String(r2));
  check('a node already on it is left alone', (await run('otaInstallOn("",{name:"n",board:"esp32dev",fw:"9.0.0 InDev"},()=>{})')) === 'same' && uploads.length == 2);
  const r3 = await run('otaInstallOn("",{name:"n",board:"wt32-eth01",fw:"0.25.0 InDev"},()=>{})');
  check('a board the feed has nothing for says so', /no firmware for wt32-eth01/.test(r3) && uploads.length == 2, String(r3));
  served.feed = feedFor('0'.repeat(64));
  await run('otaCheck()');
  const r4 = await run('otaInstallOn("",' + n + ',()=>{})');
  check("a file whose sha256 doesn't match the feed is never sent", /sha256 doesn't match/.test(r4) && uploads.length == 2, String(r4));
  served.feed = feedFor(hex(bin), bin.length - 1);
  await run('otaCheck()');
  const r5 = await run('otaInstallOn("",' + n + ',()=>{})');
  check('nor one bigger than the feed says', /bigger than the feed/.test(r5) && uploads.length == 2, String(r5));
  served.down = true;
  const e6 = await run('otaCheck()');
  check('with no internet the page says the device needs it', /needs the internet/.test(e6), String(e6));
  served.down = false;
  g.fetch = f0;
  g.XMLHttpRequest = x0;
}

// The feed CI writes (scripts/ota_feed.py), read as the page reads it: the writer and the reader
// were only ever tested apart (T-05). CI's firmware job sets AETHER_FEED_DIR to the folder that
// holds latest.json and the files; without it (an ordinary run) this is skipped.
if (process.env.AETHER_FEED_DIR) {
  const F = run('otaFeed'), dir = process.env.AETHER_FEED_DIR;
  let feed = null, why = '';
  try { feed = F.parse(fs.readFileSync(path.join(dir, 'latest.json'), 'utf8')); } catch (e) { why = e.message; }
  check('the feed CI wrote reads as the page reads it', !!feed, why);
  const vh = fs.readFileSync(path.join(web, '..', 'lib', 'aether_core', 'src', 'aether', 'version.h'), 'utf8');
  const label = /AETHER_FW_VERSION "([^"]+)"/.exec(vh)[1] + ' ' + /AETHER_FW_STAGE "([^"]+)"/.exec(vh)[1];
  check('its version is this build\'s', feed && F.str(feed.version) == label, feed && F.str(feed.version));
  for (const b of ['esp32dev', 'wt32-eth01']) {
    const e = feed && feed.boards[b], file = e && path.join(dir, e.url);
    const data = file && fs.existsSync(file) ? fs.readFileSync(file) : null;
    check(b + ': its file is there, with the size and sha256 the feed gives', !!data && data.length == e.size && F.sha256(new Uint8Array(data)) == e.sha256, e && e.url);
  }
}

// A-41: the events and the crash report come from their own route, asked for when the count moves
{
  const asks0 = node.eventAsks || 0;
  await paint(node.status);
  await wait(20);
  check('events are not asked for again while their count stays', (node.eventAsks || 0) === asks0, String(node.eventAsks));
  node.status.eventCount++;
  await paint(node.status);
  await wait(20);
  check('a new event fetches the list', node.eventAsks === asks0 + 1 && run('evts.length') === 1, String(node.eventAsks));
  run('netOpen=true;renderNet()');
  check('and the network panel lists it', String(els.netPanel ? els.netPanel.innerHTML : run('document.getElementById("netPanel").innerHTML')).includes('restarted: crash') || run('evts[0].text').includes('restarted'));
  run('netOpen=false');
  check('the crash report is there for Setup', run('crashText') === 'In loop at 0x400d1234');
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
check('records a look on the leader', notes().includes('Recorded scene 5'), notes());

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
check('records a look from a member', notes().includes('Recorded scene 6') && node.show.scenes.some(x => x.id == 6), notes());
node.taken = 'Somebody else';
clearNotes();
run('record()');
await wait(1800);
check('a number another page took is not reported as recorded',
  notes().includes('Recorded scene 8') && node.show.scenes.find(x => x.id == 7).name == 'Somebody else', notes());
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
node.posts.length = 0;
clearNotes();
run('__ask.push(false);clearLocal()');
await wait(20);
check('Clear all asks first, and does nothing on Cancel', notes().includes('ASK Release All?') && !posted('/api/release'), notes());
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

// Joining a Wi-Fi from the node's own access point (0.27.0): no restart, and the page follows the
// node to the network, at its name.local first. (Last: it leaves the page in its "moved" state.)
{
  const ap = clone(leader);
  ap.mode = 'access-point';
  delete ap.cluster;
  await paint(ap);
  check('joinable: on its own access point, only the Wi-Fi changed', run('joinable({wifiSsid:"Home",name:cfg.name})') === true);
  check('not with a fixed address', run('joinable({wifiSsid:"Home",name:cfg.name,staticIp:"10.0.0.5"})') === false);
  check('not with a new name (that needs the restart)', run('joinable({wifiSsid:"Home",name:"other"})') === false);
  await paint(leader);
  check('not when the node is on a network already', run('joinable({wifiSsid:"Home",name:cfg.name})') === false);
  await paint(ap);
  const configPosts = node.posts.filter(u => u === '/api/config').length;
  const el = id => g.document.getElementById(id);
  el('ssid').value = 'Home';
  el('wifiPass').value = 'secret123';
  el('name').value = node.cfg.name;
  el('forceAp').checked = false;
  for (const id of ['stIp', 'stMask', 'stGw', 'stDns', 'apPass']) el(id).value = '';
  run('saveNet()');
  await wait(30);
  check('Save on the access point joins, and saves no settings', !!node.joinBody && node.joinBody.ssid === 'Home' && node.joinBody.pass === 'secret123' && node.posts.filter(u => u === '/api/config').length === configPosts, JSON.stringify(node.joinBody));
  clearNotes();
  await paint({ ...ap, wifiJoin: { state: 'failed', ssid: 'Home', why: "the network wasn't found" } });
  check('a join that failed is said', notes().includes("Couldn't join Home") && run('jn') === null, notes());
  run('renderSetup()');
  check('and shown in Setup', String(g.document.getElementById('wifiJoin').textContent).includes('still on its own access point'), String(g.document.getElementById('wifiJoin').textContent));
  check('reach: a node that doesn\'t answer', (await run('reach("up.test")')) === false);
  node.reach = new Set(['aethernode-ab12.local']);
  check('and one that does', (await run('reach("aethernode-ab12.local")')) === true);
  node.reach = new Set();
  g.location.href = '';
  await paint({ ...ap, ip: '192.168.1.57', wifiJoin: { state: 'joined', ssid: 'Home', ip: '192.168.1.57', host: 'aethernode-ab12.local', closeInS: 1 } });
  await wait(20);
  check('joined: the page says where the node is', String(els.lostBar.textContent).includes('aethernode-ab12.local (192.168.1.57)'), String(els.lostBar.textContent));
  await wait(40);
  check('and doesn\'t move while neither answers', g.location.href === '');
  node.reach = new Set(['192.168.1.57', 'aethernode-ab12.local']);
  await wait(60);
  check('it opens the node at its name.local once that answers', g.location.href === 'http://aethernode-ab12.local/', g.location.href);
}

// 0.29.0: the bulb timing while several bulbs change (Setup > Output)
{
  const el = id => g.document.getElementById(id);
  node.cfgBodies = [];
  el('bulbBusyMs').value = '15', el('bulbGapMs').value = '2';
  run('saveBulbRush()');
  await wait(20);
  const last = node.cfgBodies[node.cfgBodies.length - 1] || {};
  check('bulb timing: Save sends both numbers', last.bulbBusyMs === 15 && last.bulbGapMs === 2, JSON.stringify(node.cfgBodies));
  node.cfgBodies = [];
  el('bulbBusyMs').value = '4';
  run('saveBulbRush()');
  el('bulbBusyMs').value = '20', el('bulbGapMs').value = '0';
  run('saveBulbRush()');
  await wait(20);
  check('a send time of 1-4 or a gap of 0 is not sent', node.cfgBodies.length === 0, JSON.stringify(node.cfgBodies));
  el('bulbBusyMs').value = '0', el('bulbGapMs').value = '3';
  run('saveBulbRush()');
  await wait(20);
  check('0 (the normal send time) is', (node.cfgBodies[0] || {}).bulbBusyMs === 0, JSON.stringify(node.cfgBodies));
  el('bulbBusyMs').value = '20', el('bulbGapMs').value = '3';
  run('rushShow()');
  check('the pass time shown is bulbs x (send + gap)', +el('rushMs').textContent === +el('rushN').textContent * 23, el('rushN').textContent + ' ' + el('rushMs').textContent);
}

// 0.32.0: Bring every node up to this one's version. The node plans it; each node on the plan is
// asked to fetch the firmware from this one with its ticket, one at a time, and waited for. A node
// from before 0.32.0 is sent this node's own firmware by the page instead, without being asked to
// fetch (0.32.1: it can't answer that, and a real browser saw no answer at all).
{
  const f0 = g.fetch, x0 = g.XMLHttpRequest, self = new Uint8Array(crypto.randomBytes(2000));
  const up = { pulls: [], uploads: [], fw: {}, pullError: {} };
  const plan = { name: 'a', ip: '192.0.2.1', fw: '0.32.1 Alpha', board: 'esp32dev',
    steps: [{ name: 'b', ip: '192.0.2.2', fw: '0.32.0 Alpha' }, { name: 'c', ip: '192.0.2.3', fw: '0.30.2 Alpha' }],
    skipped: [{ name: 'd', why: 'built for the wt32-eth01 board' }] };
  g.fetch = async (u, o = {}) => {
    if (u === '/api/firmware/plan') return res(200, plan);
    if (u === '/api/auth' || /^http:\/\/192\.0\.2\.\d\/api\/auth$/.test(u)) return res(200, {});
    if (u === '/api/firmware/ticket') return res(200, { ticket: 'f'.repeat(32), fw: plan.fw, board: plan.board });
    if (u === '/api/firmware/self') return new Response(self);
    let m = /^http:\/\/(192\.0\.2\.\d)\/api\/update\/pull$/.exec(u);
    if (m) {
      if (m[1] === '192.0.2.3') { up.askedOld = true; throw new TypeError('Failed to fetch'); }  // before 0.32.0: the browser's CORS check fails
      up.pulls.push({ ip: m[1], body: JSON.parse(o.body) });
      if (!up.pullError[m[1]]) up.fw[m[1]] = plan.fw;
      return res(200, { ok: true, pulling: true });
    }
    m = /^http:\/\/(192\.0\.2\.\d)\/api\/status$/.exec(u);
    if (m) return res(200, { firmware: up.fw[m[1]] || '0.30.2 Alpha', pullError: up.pullError[m[1]] || undefined });
    return f0(u, o);
  };
  g.XMLHttpRequest = class {
    constructor() { this.upload = {}; }
    open(meth, u) { this.u = u; }
    setRequestHeader() {}
    send(fd) { const file = fd.get('firmware'); file.arrayBuffer().then(a => { up.uploads.push({ u: this.u, bytes: new Uint8Array(a) }); up.fw[new URL(this.u).hostname] = plan.fw; this.status = 200; this.responseText = '{"ok":true}'; this.onload(); }); }
  };
  const msg = () => String(g.document.getElementById('fwAll').textContent);
  await run('__ask.push(true);bringUp()');
  const p0 = up.pulls[0] || { body: {} };
  check('bring up: the first node is asked to fetch from this one, with the ticket', up.pulls.length === 1 && p0.ip === '192.0.2.2' && p0.body.from === '192.0.2.1' && p0.body.ticket === 'f'.repeat(32) && p0.body.fw === plan.fw && p0.body.board === 'esp32dev', JSON.stringify(up.pulls));
  const sent = up.uploads[0];
  check('a node too old to fetch is sent this node\'s own firmware by the page', up.uploads.length === 1 && sent.u === 'http://192.0.2.3/api/update' && Buffer.compare(Buffer.from(sent.bytes), Buffer.from(self)) === 0, JSON.stringify(up.uploads.map(x => x.u)));
  check('and it was never asked to fetch', !up.askedOld);
  check('and the page says they are done, and which were left', /^Done: b, c are on 0\.32\.1 Alpha\. Left as they are: d \(built for the wt32-eth01 board\)/.test(msg()), msg());
  // a fetch that fails stops it there, with the node's reason
  up.pulls = [], up.uploads = [], up.fw = {}, up.pullError = { '192.0.2.2': "couldn't reach 192.0.2.1" };
  await run('__ask.push(true);bringUp()');
  check('a node that couldn\'t fetch stops it, saying why, and the rest are left', /^Stopped: b couldn't fetch it: couldn't reach 192\.0\.2\.1/.test(msg()) && up.uploads.length === 0, msg());
  // a node from before 0.31.0 with no admin password takes firmware only over its own Wi-Fi (423)
  const f1 = g.fetch;
  g.fetch = async (u, o = {}) => u === 'http://192.0.2.3/api/auth' ? res(423, { error: 'Locked' }) : f1(u, o);
  up.pulls = [], up.uploads = [], up.fw = {}, up.pullError = {};
  await run('__ask.push(true);bringUp()');
  check('an older node with no admin password stops it, saying to set one here', /^Stopped: c \(from before 0\.31\.0\) has no admin password/.test(msg()) && up.uploads.length === 0, msg());
  g.fetch = f1;
  // nothing to do
  const steps = plan.steps;
  plan.steps = [];
  await run('bringUp()');
  check('with every node up to date it says so, and asks nothing', /^No node needs 0\.32\.1 Alpha\./.test(msg()), msg());
  plan.steps = steps;
  g.fetch = f0;
  g.XMLHttpRequest = x0;
}

// 0.31.0: the page asks for the admin password itself, once, and sends the session it gets back
{
  node.pass = 'letmein1', node.session = 'S1', node.authSeen = [];
  run('var __ab=askBox,__pw="letmein1";askBox=async(t,x,o)=>o.input?__pw:true;keepSess("")');
  node.posts.length = 0;
  await run('api("/api/master",{value:0.5}).catch(()=>{})');
  await wait(20);
  check('a change refused for the login asks for it, logs in and is sent again', node.posts.join(' ') === '/api/master /api/login /api/master' && run('sess') === 'S1', node.authSeen.join(' | '));
  node.posts.length = 0;
  await run('api("/api/master",{value:0.4})');
  check('and the next one carries it without asking', node.posts.join(' ') === '/api/master', node.posts.join(' '));
  node.posts.length = 0;
  run('__pw=null');
  node.session = 'S2';  // the password changed somewhere else
  await run('api("/api/master",{value:0.3},true).catch(()=>{})');
  check('an old login is dropped, and with no password typed nothing more is sent', node.posts.join(' ') === '/api/master' && run('sess') === '', node.posts.join(' '));
  node.posts.length = 0;
  await run('fetch("/api/status")');
  check("the page's own reading never asks for it", !node.posts.length);
  await paint({ ...clone(leader), locked: true });
  check('a locked node opens on its login', g.document.getElementById('lockBox').style.display === 'flex');
  run('keepSess("S2")');
  check('and not once logged in', g.document.getElementById('lockBox').style.display === 'none');
  run('askBox=__ab;keepSess("")');
  node.pass = '';
  await paint(clone(leader));
}

// 0.33.0: the map. Light 1 is placed at the top left, light 2 not placed (the page puts it in its grid).
// The map is 291 px square: 255 inside an 18 px inset, so a pixel is a step.
{
  node.cfg.fixtures = [{ id: 1, address: 1, personality: '5ch', name: 'Light 1', pos: [0, 0] }, { id: 2, address: 6, personality: '5ch', name: 'Light 2' }];
  await run('loadCfg()');
  await paint(clone(leader));
  g.document.getElementById('map').getBoundingClientRect = () => ({ left: 0, top: 0, width: 291, height: 291 });
  run('setView("map")');
  const p2 = run('mapPos(2,1)'), at = (x, y) => '{clientX:' + (x + 18) + ',clientY:' + (y + 18) + ',pointerId:1}';
  const selected = () => run('JSON.stringify([...sel].sort())');
  check('the map shows each light in its colour, instead of the tiles',
    String(els.map.innerHTML).includes('Light 2') && String(els.map.innerHTML).includes('rgb(') && els.cards.style.display === 'none');
  check('a light not placed gets a place of its own', p2[0] > 20 && p2[1] > 20, JSON.stringify(p2));
  run('selectNone();mapDown(' + at(3, 2) + ');mapUp()');
  check('tapping a light selects it', selected() === '[1]', selected());
  run('mapDown(' + at(3, 2) + ');mapUp()');
  check('and tapping it again deselects it', selected() === '[]', selected());
  run('mapDown(' + at(0, 0) + ');mapMove(' + at(p2[0] + 10, p2[1] + 10) + ');mapUp()');
  check('a box selects the lights inside it', selected() === '[1,2]', selected());
  run('mapDown(' + at(p2[0] - 5, p2[1] - 5) + ');mapMove(' + at(255, 255) + ');mapUp()');
  check('a new box replaces the selection', selected() === '[2]', selected());
  run('mapDown({clientX:18,clientY:18,pointerId:1,shiftKey:true});mapMove(' + at(5, 5) + ');mapUp()');
  check('and with Shift adds to it', selected() === '[1,2]', selected());
  check('the selection feeds the programmer', String(els.selInfo.textContent) === '2 SELECTED', String(els.selInfo.textContent));
  // Layout: dragging a selected light moves the selection with it, saved as one edit of those lights
  node.cfgBodies = [];
  run('mapLay=true;mapDown(' + at(0, 0) + ');mapMove(' + at(100, 50) + ')');
  check('a drag in Layout moves the light on the map', run('JSON.stringify(mapPos(1,0))') === '[100,50]');
  await run('mapUp()');
  await wait(10);
  const body = JSON.stringify(node.cfgBodies[0]);
  check('and saves where the selected lights now are',
    body === JSON.stringify({ lightEdits: [{ id: 1, pos: [100, 50] }, { id: 2, pos: [Math.min(255, p2[0] + 100), Math.min(255, p2[1] + 50)] }] }), body);
  node.cfgBodies = [];
  run('selectNone();mapDown(' + at(3, 2) + ');mapUp()');
  check('a tap in Layout still selects, and saves nothing', selected() === '[1]' && !node.cfgBodies.length, selected());
  run('mapLay=false;setView("tiles");selectNone()');
}

// 0.39.0: firmware over the cluster link. The cluster panel offers to send this node's firmware to
// each member, and shows how it goes: on the sending node's page and on the member's.
{
  const s = clone(leader);
  s.cluster.fwSend = { node: '020000000002', name: 'aethernode-0002', state: 'sending', fw: '0.39.0 Alpha', size: 1048576, done: 524288, ageS: 3 };
  await paint(s);
  run('renderCluster()');
  let h = String(els.clBody.innerHTML);
  check('each member has Send firmware', h.includes("fwLinkSend('020000000002')") && h.includes("fwLinkSend('020000000003')"), h.slice(0, 200));
  check('a send shows how far it got, with Cancel', h.includes("Sending this node's firmware (0.39.0 Alpha) to aethernode-0002: 50% (512 of 1024 KB)") && h.includes('fwLinkCancel()'));
  node.posts.length = 0;
  run('__ask.push(true)');
  await run("fwLinkSend('020000000002')");
  check('Send firmware asks first, then asks the node to send it', posted('/api/cluster/firmware') && notes().includes("ASK Send this node's firmware to aethernode-0002?"), notes());
  s.cluster.fwSend = Object.assign(s.cluster.fwSend, { state: 'failed', why: 'that firmware is for the wt32-eth01 board, and this node is a esp32dev', ageS: 5 });
  await paint(s);
  run('renderCluster()');
  h = String(els.clBody.innerHTML);
  check('a send that failed says why, and that the member keeps its firmware',
    h.includes("Couldn't update aethernode-0002: that firmware is for the wt32-eth01 board") && h.includes('It keeps its firmware') && !h.includes('fwLinkCancel()'));
  s.cluster.fwSend.ageS = 700;
  await paint(s);
  run('renderCluster()');
  check('and the result goes after 10 minutes', !String(els.clBody.innerHTML).includes("Couldn't update"));
  const m = clone(member);
  m.cluster.fwTake = { node: '020000000001', name: 'aethernode-0001', state: 'sending', fw: '0.39.0 Alpha', size: 1000, done: 250, ageS: 9 };
  await paint(m);
  run('renderCluster()');
  check("the member's page shows the firmware arriving", String(els.clBody.innerHTML).includes('Taking firmware 0.39.0 Alpha from aethernode-0001: 25%'));
  await paint(clone(leader));
}

console.log(failed ? '\nSome checks failed.' : '\nAll page checks passed.');
process.exit(failed ? 1 : 0);
