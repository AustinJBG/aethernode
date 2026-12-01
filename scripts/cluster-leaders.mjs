// Asks each node who it thinks leads its cluster, a few times a few seconds apart, and says
// whether they agree. It only reads each node's status. Useful while a cluster is being updated.
//
//   node scripts/cluster-leaders.mjs <node-ip> <node-ip> ... [--rounds 3] [--gap 3000]
import http from 'node:http';

const args = process.argv.slice(2);
const opt = (name, dflt) => {
  const i = args.indexOf('--' + name);
  if (i < 0) return dflt;
  const v = +args[i + 1];
  args.splice(i, 2);
  return v > 0 ? v : dflt;
};
const rounds = opt('rounds', 3), gap = opt('gap', 3000);
const nodes = args.filter((a) => !a.startsWith('--'));
if (!nodes.length) {
  console.error('usage: node scripts/cluster-leaders.mjs <node-ip> <node-ip> ... [--rounds 3] [--gap 3000]');
  process.exit(2);
}

const status = (ip) => new Promise((res) => {
  const rq = http.get({ host: ip, path: '/api/status', timeout: 5000, agent: false }, (r) => {
    let s = '';
    r.on('data', (d) => (s += d)).on('end', () => { try { res(JSON.parse(s)); } catch { res(null); } });
  });
  rq.on('timeout', () => { rq.destroy(); res(null); });
  rq.on('error', () => res(null));
});

let odd = false;
for (let i = 0; i < rounds; i++) {
  const all = await Promise.all(nodes.map(status));
  const line = nodes.map((ip, k) => {
    const j = all[k];
    if (!j) return ip + ': no answer';
    const c = j.cluster;
    if (!c) return j.name + ' ' + j.firmware.split(' ')[0] + ' standalone';
    return j.name + ' ' + j.firmware.split(' ')[0] + ' ' + c.role + ' (leader ' + String(c.leader).slice(-4) + ', v' + c.version +
      (c.synced ? '' : ', not synced') + ', up ' + j.uptimeS + 's, ' + Math.round(j.heap / 1024) + 'KB)';
  });
  // a node taking an update is out of the cluster until it restarts: it isn't counted
  const inIt = all.filter((j) => j && j.cluster && j.cluster.role !== 'updating');
  const claim = inIt.filter((j) => j.cluster.role === 'leader').length, named = new Set(inIt.map((j) => j.cluster.leader));
  const agree = named.size <= 1;
  if (claim > 1 || !agree) odd = true;
  console.log(line.join(' | ') + '  => ' + claim + ' leader(s), ' + (agree ? 'all agree' : 'DISAGREE on who'));
  if (i < rounds - 1) await new Promise((r) => setTimeout(r, gap));
}
process.exit(odd ? 1 : 0);
