// Every web route that changes something must check who is asking before it does anything (T-16).
//
// Reads firmware/src/web.cpp, finds each g_server.on(path, HTTP_xxx, handler) (and the show's
// control routes registered from the kControlRoutes table), and for each one that is not GET or
// OPTIONS finds the handler's body and checks that its first statement is an auth gate:
//     if (!allow(...)) return;   if (!authorised()) return;   if (!adminOnly()) return;   if (!risky(...)) return;
// (or `if (!authorised() || ...) return;`, the gate evaluated first), with nothing before it but
// addCors() and declarations that run nothing (`uint8_t l;`).A handler that only calls another handler (the table's
// `[] { handleSceneUpdate(0); }`) passes if that one does. A route that needs no gate, or is gated
// another way, goes in ALLOW below with the reason, and is then checked the way the reason says.
//
// Run: node scripts/route-auth-check.mjs [--list]   (exits 1 naming each route that fails;
// --list prints every route with its gate). CI runs it in the page job (firmware.yml).
import { readFileSync } from 'node:fs';

const SOURCE = new URL('../firmware/src/web.cpp', import.meta.url);
const GATES = ['allow', 'authorised', 'adminOnly', 'risky'];
const BEFORE_GATE = ['addCors'];  // calls allowed ahead of the gate (CORS headers only, no state)

// Routes gated some other way. Each has a check of its own: if that check stops holding, the
// route fails like an ungated one. A stale entry (no such route any more) fails too.
const ALLOW = {
  'POST /api/update': {
    reason: 'The firmware upload. The server streams the body to handleUpdateChunk before ' +
      'handleUpdateDone runs, so the gate is at the start of the upload (verdict at Level::Risky ' +
      'sets g_updateAllowed) and in web_guard\'s limitsFor (kBig refuses it from the headers, ' +
      'before any body is read); handleUpdateDone answers only with g_updateAllowed or risky().',
    check(src, fn) {
      const chunk = fn('handleUpdateChunk'), done = fn('handleUpdateDone'), limits = fn('limitsFor');
      const faults = [];
      if (!chunk || !/g_updateAllowed\s*=\s*verdict\(\s*Level::Risky\b/.test(chunk)) faults.push('handleUpdateChunk no longer sets g_updateAllowed from verdict(Level::Risky, ...)');
      if (!chunk || !/if\s*\(\s*!g_updateAllowed\s*\)/.test(chunk)) faults.push('handleUpdateChunk no longer stops when !g_updateAllowed');
      if (!done || !/const bool allowed = g_updateAllowed;/.test(done) || !/if\s*\(\s*!allowed\s*\)\s*return\s+risky\(/.test(done)) faults.push('handleUpdateDone no longer answers a request that was not allowed through risky()');
      if (!limits || !/\{\s*"\/api\/update"\s*,\s*Level::Risky\b/.test(limits)) faults.push('limitsFor\'s kBig no longer gates /api/update at Level::Risky');
      return faults;
    },
  },
  'POST /api/login': {
    reason: 'The login itself (0.31.0): it takes the admin password and answers the session. Gated ' +
      'by what a login needs instead: held off after wrong passwords (g_logins), refused from another ' +
      "site's page (originAllowed), the password compared in constant time and a wrong one counted.",
    check(src, fn) {
      const f = fn('handleLogin'), faults = [];
      if (!f || !/if\s*\(\s*g_logins\.held\(/.test(f)) faults.push('handleLogin no longer checks g_logins.held first');
      if (!f || !/access::originAllowed\(/.test(f)) faults.push("handleLogin no longer refuses other sites' pages (originAllowed)");
      if (!f || !/equalsConstantTime\(/.test(f)) faults.push('handleLogin no longer compares the password in constant time');
      if (!f || !/g_logins\.failed\(/.test(f)) faults.push('handleLogin no longer counts a wrong password');
      return faults;
    },
  },
};

// ---- a small C++ reader: comments blanked (newlines kept), strings and chars left as they are ----
function stripComments(text) {
  let out = '';
  for (let i = 0; i < text.length;) {
    const c = text[i], d = text[i + 1];
    if (c === '/' && d === '/') {
      while (i < text.length && text[i] !== '\n') { out += ' '; i++; }
    } else if (c === '/' && d === '*') {
      const end = text.indexOf('*/', i + 2);
      const stop = end < 0 ? text.length : end + 2;
      out += text.slice(i, stop).replace(/[^\n]/g, ' ');
      i = stop;
    } else if (c === '"' || c === '\'') {
      let j = i + 1;
      while (j < text.length && text[j] !== c) j += text[j] === '\\' ? 2 : 1;
      out += text.slice(i, j + 1);
      i = j + 1;
    } else {
      out += c;
      i++;
    }
  }
  return out;
}

// Index just past the bracket matching the one at `open` (skipping strings)
function matchClose(src, open) {
  const pairs = { '(': ')', '{': '}', '[': ']' };
  const stack = [];
  for (let i = open; i < src.length; i++) {
    const c = src[i];
    if (c === '"' || c === '\'') {
      let j = i + 1;
      while (j < src.length && src[j] !== c) j += src[j] === '\\' ? 2 : 1;
      i = j;
    } else if (pairs[c]) stack.push(pairs[c]);
    else if (c === ')' || c === '}' || c === ']') {
      if (stack.pop() !== c) throw new Error(`unbalanced ${c} at ${lineOf(src, i)}`);
      if (!stack.length) return i + 1;
    }
  }
  throw new Error(`no closing bracket for the one at line ${lineOf(src, open)}`);
}

// Split "a, f(b, c), [] { d; }" at its top-level commas
function splitArgs(s) {
  const args = [];
  let depth = 0, start = 0;
  for (let i = 0; i < s.length; i++) {
    const c = s[i];
    if (c === '"' || c === '\'') {
      let j = i + 1;
      while (j < s.length && s[j] !== c) j += s[j] === '\\' ? 2 : 1;
      i = j;
    } else if ('({['.includes(c)) depth++;
    else if (')}]'.includes(c)) depth--;
    else if (c === ',' && depth === 0) {
      args.push(s.slice(start, i).trim());
      start = i + 1;
    }
  }
  args.push(s.slice(start).trim());
  return args;
}

const lineOf = (src, i) => src.slice(0, i).split('\n').length;

// The body (inside the braces) of a function definition, or null
function functionBody(src, name) {
  const re = new RegExp(`(?:^|[\\s;}])(?:static\\s+)?(?:inline\\s+)?[\\w:<>]+[\\s*&]+${name}\\s*\\([^;{)]*\\)\\s*(?:const\\s*)?\\{`, 'g');
  const m = re.exec(src);
  if (!m) return null;
  const open = m.index + m[0].length - 1;
  return src.slice(open + 1, matchClose(src, open) - 1);
}

function lambdaBody(expr) {
  const open = expr.indexOf('{');
  if (!/^\[[^\]]*\]\s*(\([^)]*\)\s*)?(mutable\s*)?\{/.test(expr) || open < 0) return null;
  return expr.slice(open + 1, matchClose(expr, open) - 1);
}

// The gate a handler body starts with, or why it has none
function gateOf(src, body, seen = new Set()) {
  let rest = body.trim();
  const before = new RegExp(`^(?:${BEFORE_GATE.join('|')})\\s*\\(\\s*\\)\\s*;\\s*`);
  // and plain local declarations with no initialiser (`uint8_t l;`): nothing runs
  const decl = /^(?!(?:return|delete|throw|goto)\b)(?:const\s+)?[\w:<>]+\s+\w+\s*;\s*/;
  for (let m; (m = before.exec(rest) || decl.exec(rest));) rest = rest.slice(m[0].length);
  // `if (!gate(...)) return` or `if (!gate(...) || ...) return`: the gate is evaluated first
  const gate = new RegExp(`^if\\s*\\(\\s*!\\s*(${GATES.join('|')})\\s*\\(([^()]*)\\)\\s*(?:\\)\\s*return\\b|\\|\\|)`).exec(rest);
  if (gate) return { gate: `${gate[1]}(${gate[2].trim()})` };
  // A body that only hands over to another handler: `handleSceneUpdate(0);`
  const call = /^(\w+)\s*\(([^;]*)\)\s*;$/.exec(rest);
  if (call && !seen.has(call[1])) {
    const inner = functionBody(src, call[1]);
    if (inner === null) return { fault: `calls ${call[1]}(), whose definition wasn't found` };
    seen.add(call[1]);
    const g = gateOf(src, inner, seen);
    return g.gate ? { gate: `${g.gate} via ${call[1]}()` } : { fault: `${call[1]}(): ${g.fault}` };
  }
  const first = rest.split('\n')[0].trim();
  return { fault: `its first statement is not an auth gate (${GATES.join('/')}): "${first.slice(0, 80)}"` };
}

function handlerBody(src, expr) {
  if (/^\w+$/.test(expr)) {
    const b = functionBody(src, expr);
    return b === null ? { fault: `handler ${expr}() has no definition in web.cpp` } : { body: b, name: `${expr}()` };
  }
  const b = lambdaBody(expr);
  return b === null ? { fault: `handler "${expr.slice(0, 40)}" is neither a function name nor a lambda` } : { body: b, name: 'lambda' };
}

function controlRoutes(src) {
  const m = /kControlRoutes\s*\[\s*\]\s*=\s*\{/.exec(src);
  if (!m) throw new Error('no kControlRoutes table in web.cpp');
  const open = m.index + m[0].length - 1;
  const inner = src.slice(open + 1, matchClose(src, open) - 1);
  return splitArgs(inner).filter(Boolean).map((entry) => {
    const [pat, handler] = splitArgs(entry.replace(/^\{|\}$/g, ''));
    return { path: JSON.parse(pat), handler, line: lineOf(src, open + 1 + inner.indexOf(entry)) };
  });
}

export function checkRoutes(text) {
  const src = stripComments(text);
  const routes = [];
  for (const m of src.matchAll(/\bg_server\.on\s*\(/g)) {
    const open = m.index + m[0].length - 1;
    const args = splitArgs(src.slice(open + 1, matchClose(src, open) - 1));
    const [pathExpr, method, handler] = args;
    const line = lineOf(src, m.index);
    if (/\br\.pattern\b/.test(pathExpr)) {
      // The control routes: `run` passes the request to the cluster's leader or calls the
      // table's handler; the handler is what must be gated (passToLeader checks authorised()
      // itself before forwarding)
      for (const r of controlRoutes(src)) routes.push({ method, path: r.path, handler: r.handler, line: r.line, table: true });
      continue;
    }
    const lit = /"([^"]*)"/.exec(pathExpr);
    if (!lit) throw new Error(`line ${line}: can't read the path of g_server.on(${pathExpr}, ...)`);
    routes.push({ method, path: lit[1], handler, upload: args[3], line });
  }
  // Two registrations of the loop (UriBraces or not) name the same table: keep each route once
  const unique = [...new Map(routes.map((r) => [`${r.method} ${r.path}`, r])).values()];

  const fn = (name) => functionBody(src, name);
  const results = [];
  const used = new Set();
  for (const r of unique) {
    const verb = r.method.replace(/^HTTP_/, '');
    const key = `${verb} ${r.path}`;
    if (verb === 'GET' || verb === 'OPTIONS') continue;
    if (ALLOW[key]) {
      used.add(key);
      const faults = ALLOW[key].check(src, fn);
      results.push({ key, line: r.line, gate: faults.length ? null : 'allowlisted: ' + ALLOW[key].reason.split('.')[0], fault: faults.join('; ') });
      continue;
    }
    const h = handlerBody(src, r.handler);
    if (h.fault) { results.push({ key, line: r.line, fault: h.fault }); continue; }
    const g = gateOf(src, h.body);
    results.push({ key, line: r.line, gate: g.gate && `${g.gate} in ${h.name}`, fault: g.fault && `${h.name}: ${g.fault}` });
  }
  for (const key of Object.keys(ALLOW)) {
    if (!used.has(key)) results.push({ key, line: 0, fault: 'allowlisted, but web.cpp has no such route any more: remove it from ALLOW' });
  }
  return results;
}

if (process.argv[1] && import.meta.url === new URL(`file://${process.argv[1].replace(/\\/g, '/').replace(/^\/?/, '/')}`).href) {
  const results = checkRoutes(readFileSync(SOURCE, 'utf8'));
  const bad = results.filter((r) => r.fault);
  if (process.argv.includes('--list')) {
    for (const r of results) console.log(`${r.fault ? 'FAIL' : 'ok  '} ${r.key.padEnd(34)} ${r.fault || r.gate}`);
  }
  if (bad.length) {
    for (const r of bad) console.error(`::error file=firmware/src/web.cpp,line=${r.line}::${r.key} has no auth gate first: ${r.fault}`);
    console.error(`${bad.length} of ${results.length} changing routes are not gated (scripts/route-auth-check.mjs)`);
    process.exit(1);
  }
  console.log(`route auth OK: all ${results.length} routes that change something check who is asking first`);
}
