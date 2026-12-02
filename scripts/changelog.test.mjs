// Tests for scripts/changelog-md.mjs's checks (T-29). Run: node --test scripts/changelog.test.mjs
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { validate, numberingFault, renderChangelog } from './changelog-md.mjs';

const entry = (type = 'fixed', title = 'A thing', detail = 'What it means for the show.') => ({ type, title, detail });
const release = (version, date, entries = [entry()], stage = 'InDev') => ({ version, stage, date, entries });
const good = () => ({
  releases: [
    release('0.3.1', '2026-11-30'),
    release('0.3.0', '2026-11-29', [entry('added')]),
    release('0.2.0', '2026-11-29', [entry('added')]),
  ],
});
const faultFor = (log, version) => validate(log).find((f) => f.startsWith(version + ':'));

test('a well-formed changelog has no faults', () => {
  assert.deepEqual(validate(good()), []);
});

test('the real changelog.json passes, and renders', () => {
  const log = JSON.parse(readFileSync(new URL('../changelog.json', import.meta.url), 'utf8'));
  assert.deepEqual(validate(log), []);
  assert.equal(numberingFault(log), '');
  assert.match(renderChangelog(log), /^# Changelog/);
});

test('rejects a duplicated version, naming it', () => {
  const log = good();
  log.releases.splice(1, 0, release('0.3.1', '2026-11-30'));
  assert.match(faultFor(log, '0.3.1'), /more than once/);
});

test('rejects a release out of order, naming it', () => {
  const log = good();
  [log.releases[1], log.releases[2]] = [log.releases[2], log.releases[1]];
  assert.match(faultFor(log, '0.3.0'), /listed below 0\.2\.0/);
});

test('rejects a date later than the release above', () => {
  const log = good();
  log.releases[1].date = '2026-12-05';
  assert.match(faultFor(log, '0.3.0'), /after 0\.3\.1/);
});

test('rejects a date that is not ISO or not real', () => {
  const log = good();
  log.releases[0].date = '30/11/2026';
  log.releases[1].date = '2026-02-30';
  assert.match(faultFor(log, '0.3.1'), /not a real YYYY-MM-DD/);
  assert.match(faultFor(log, '0.3.0'), /not a real YYYY-MM-DD/);
});

test("rejects type 'fix'", () => {
  const log = good();
  log.releases[0].entries[0].type = 'fix';
  assert.match(faultFor(log, '0.3.1'), /type "fix" is not one of/);
});

test('rejects a missing or blank title, and a missing detail', () => {
  const log = good();
  delete log.releases[0].entries[0].title;
  log.releases[1].entries[0].title = '   ';
  delete log.releases[2].entries[0].detail;
  assert.match(faultFor(log, '0.3.1'), /no title/);
  assert.match(faultFor(log, '0.3.0'), /no title/);
  assert.match(faultFor(log, '0.2.0'), /no detail/);
});

test('rejects an unknown stage, accepts none', () => {
  const log = good();
  log.releases[0].stage = 'Gamma';
  delete log.releases[1].stage;
  log.releases[2].stage = '';
  assert.deepEqual(validate(log).map((f) => f.split(':')[0]), ['0.3.1']);
});

test('rejects a release with no entries and a malformed version', () => {
  const log = good();
  log.releases[0].entries = [];
  log.releases[2].version = '0.2';
  assert.match(faultFor(log, '0.3.1'), /no entries/);
  assert.match(faultFor(log, '0.2'), /not like 1\.2\.3/);
});
