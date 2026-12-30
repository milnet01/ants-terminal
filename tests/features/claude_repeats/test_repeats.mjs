// ANTS-5164 — when the add-on says that Claude goes round in circles, run
// through register.js. Contract: spec.md beside this file.
import assert from 'node:assert/strict'
import { cpSync, mkdtempSync, rmSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { join } from 'node:path'
import { after, test } from 'node:test'
import { fileURLToPath, pathToFileURL } from 'node:url'

const MOD = fileURLToPath(new URL('../../../packaging/claude-mod', import.meta.url))
const ME = 'c17cfddc-0438-4f68-b104-d728c37aedc9'
const scratch = mkdtempSync(join(tmpdir(), 'ants-claude-repeats-'))
after(() => rmSync(scratch, { recursive: true, force: true }))

let copies = 0
let clock = 1_000_000
Date.now = () => clock

// A session with the add-on loaded fresh. call() gives what Claude reads.
async function session(config = '{}', broken = false) {
  const written = []
  let changedAt = 1
  const absent = async path => { throw new Error(path + ' failed: ENOENT') }
  const isConfig = path => path === '/home/u/.config/ants-terminal/config.json'
  const $ = {
    env: { get: async name => ({ HOME: '/home/u' })[name] },
    plugin: { root: '/data/ants-terminal/claude-mod' },
    session: { cwd: async () => '/home/u/app', id: async () => ME },
    ui: { log: () => {} },
    fs: {
      stat: async path => isConfig(path) ? { kind: 'file', size: config.length, mtimeMs: changedAt } : absent(path),
      read: async path => isConfig(path) ? config : absent(path),
      list: async () => [],
      write: async (path, text) => { if (broken) throw new Error('ENOSPC'); written.push([path, text]) },
    },
  }
  const dir = join(scratch, String(++copies))
  cpSync(MOD, dir, { recursive: true })
  const { register } = await import(pathToFileURL(join(dir, 'hooks/register.js')).href)
  const hooks = {}
  register((event, ...rest) => { hooks[event + (rest[1] ? rest[0].tool : '')] = rest.at(-1); return { catch: () => {} } })
  let calls = 0
  return {
    written,
    call: (e, answer) => hooks['tool.call']($, { tool_use_id: 't' + ++calls, ...e }, async () => answer),
    configure: text => { config = text; clock += 1001; changedAt = clock },
    script: async agentId => hooks['tool.callREPL']($, { tool: 'REPL', agentId }, async e => e),
    says: async (kind, agentId) => hooks['prompt.submit']($, { text: 'x', origin: { kind }, agentId }, async e => e),
  }
}

const bash = (command, more = {}) => ({ tool: 'Bash', command, ...more })
const fine = text => ({ ref: 1, result: { stdout: text }, text, isReadOnly: true })
const done = text => ({ ref: 1, result: { stdout: text }, text })   // it may have changed something
const failed = text => ({ ref: 1, isError: true, result: text, text })
const isTold = answer => (answer.context ?? []).some(line => line.includes('keep making this same call'))

test('INV-1 the third call alike is told to Claude and to Ants', async () => {
  const s = await session()
  const answer = fine('same')
  assert.equal(await s.call(bash('ls', { description: 'List' }), answer), answer)
  assert.equal(await s.call(bash('ls', { description: 'Look again' }), answer), answer)
  assert.deepEqual(s.written, [])
  const third = await s.call(bash('ls'), { ...answer, context: ['before'] })
  assert.ok(isTold(third))
  assert.equal(third.context[0], 'before')
  assert.equal(third.text, 'same')
  assert.equal(third.ref, 1)
  assert.deepEqual(s.written, [['/data/ants-terminal/claude-mod/../contexts/' + ME + '.repeat', 'Bash']])
  // Told again only after three more.
  const after = []
  for (let i = 0; i < 3; i++) after.push(isTold(await s.call(bash('ls'), answer)))
  assert.deepEqual(after, [false, false, true])
})

test('INV-1 another call, another answer or a longer limit is not alike', async () => {
  const s = await session()
  for (const text of ['1 failed', '2 failed', '3 failed']) assert.ok(!isTold(await s.call(bash('make test'), failed(text))))
  for (const n of [1, 2, 3]) assert.ok(!isTold(await s.call(bash('ls ' + n), fine('same'))))
  for (const timeout of [1, 2, 3]) assert.ok(!isTold(await s.call(bash('slow', { timeout }), failed('timed out'))))
  // Long answers that differ in one letter.
  for (const c of 'abc') assert.ok(!isTold(await s.call(bash('cat x'), fine('y'.repeat(50000) + c + 'y'.repeat(50000)))))
})

test('INV-1 a time taken, a time of day or an address is no change', async () => {
  const s = await session()
  const runs = ['FAIL in 0.37s at 10:11:12 0x7ffe01 1m23s 2026-12-30T10:11:12.345Z', 'FAIL in 12 ms at 10:11:59.5 0x7ffe02 9s 2026-12-30T10:11:12Z',
    'FAIL in 3 seconds at 23:00:00 0xAB 2h 2026-12-30T22:59:01.1Z']
  const told = []
  for (const text of runs) told.push(isTold(await s.call(bash('make test'), failed(text))))
  assert.deepEqual(told, [false, false, true])
  // In an answer that is no error it can be what Claude looks for.
  for (const text of ['p50 12 ms', 'p50 13 ms', 'p50 14 ms']) assert.ok(!isTold(await s.call(bash('bench'), fine(text))))
})

test('INV-1 another picture is another answer', async () => {
  const s = await session()
  const shot = data => ({ ref: 1, text: 'Taken.', result: [{ type: 'text', text: 'Taken.' }, { type: 'image', data, mimeType: 'image/png' }], isReadOnly: true })
  for (const data of ['AAA', 'BBB', 'CCC']) assert.ok(!isTold(await s.call({ tool: 'mcp__x__shot' }, shot(data))))
  for (const told of [false, true]) assert.equal(isTold(await s.call({ tool: 'mcp__x__shot' }, shot('CCC'))), told)
})

test('INV-2 what works after a change is no circle, what fails is', async () => {
  for (const [answer, told] of [[done('all passed'), false], [failed('1 failed'), true]]) {
    const s = await session()
    let last
    for (let i = 0; i < 3; i++) {
      await s.call({ tool: 'Edit', file_path: '/a', new_string: 'x' + i }, done('ok'))
      last = await s.call(bash('make test'), answer)
    }
    assert.equal(isTold(last), told)
  }
  const s = await session()
  for (const told of [false, false, true]) assert.equal(isTold(await s.call(bash('make test'), done('all passed'))), told)
})

test('INV-3 a script asking again and again counts once', async () => {
  const s = await session()
  for (const told of [false, false, true]) {
    await s.script()
    assert.equal(isTold(await s.call(bash('curl x'), failed('refused'))), told)
    for (let i = 0; i < 4; i++) assert.ok(!isTold(await s.call(bash('curl x'), failed('refused'))))
  }
})

test('INV-2 a failure counts over fifty calls, a success over ten', async () => {
  const lastOf = async (answer, between) => {
    const s = await session()
    let last
    for (let i = 0; i < 3; i++) {
      last = await s.call(bash('try'), answer)
      if (i < 2) for (let n = 0; n < between[i]; n++) await s.call(bash('edit ' + i + ' ' + n), fine(''))
    }
    return last
  }
  assert.ok(isTold(await lastOf(failed('no'), [23, 24])))
  assert.ok(!isTold(await lastOf(failed('no'), [24, 24])))
  assert.ok(isTold(await lastOf(fine('ok'), [3, 4])))
  assert.ok(!isTold(await lastOf(fine('ok'), [4, 4])))
  // The first is the fiftieth, or the tenth, from the last.
  assert.ok(isTold(await lastOf(failed('no'), [24, 23])))
  assert.ok(isTold(await lastOf(fine('ok'), [4, 3])))
  // A refusal is a failure, and the line goes in its reason.
  const refused = await lastOf({ deny: 'Not allowed.' }, [23, 24])
  assert.match(refused.deny, /^Not allowed\.\nAnts, .*keep making this same call/)
  assert.deepEqual(Object.keys(refused), ['deny'])
})

test('INV-3 the user asking, a tool that waits and another agent do not count', async () => {
  const s = await session()
  const twice = async e => { for (let i = 0; i < 2; i++) await s.call(e, fine('same')) }
  for (const kind of ['composer', 'bridge', 'sdk', 'scheduled-trigger']) {
    await twice(bash('ls'))
    await s.says(kind)
    assert.ok(!isTold(await s.call(bash('ls'), fine('same'))), kind)
    await s.says(kind)
  }
  await twice(bash('ls'))
  await s.says('task-notification')
  assert.ok(isTold(await s.call(bash('ls'), fine('same'))), 'a notification is not the user')

  for (const tool of ['Monitor', 'TaskOutput', 'BashOutput', 'ScheduleWakeup']) {
    await twice({ tool })
    assert.ok(!isTold(await s.call({ tool }, fine('same'))), tool)
  }

  await twice(bash('pwd'))
  assert.ok(!isTold(await s.call(bash('pwd', { agentId: 'h' }), fine('same'))))
  await s.call(bash('pwd', { agentId: 'h' }), fine('same'))
  await s.says('composer')
  assert.ok(isTold(await s.call(bash('pwd', { agentId: 'h' }), fine('same'))), 'a helper has its own count')
})

test('INV-4 the switch, in a running session', async () => {
  const s = await session('{"claude.warn_repeats": false}')
  for (let i = 0; i < 4; i++) assert.ok(!isTold(await s.call(bash('ls'), fine('same'))))
  assert.deepEqual(s.written, [])
  s.configure('{}')
  for (const told of [false, false, true]) assert.equal(isTold(await s.call(bash('ls'), fine('same'))), told)
})

test('INV-5 a failure to tell Ants, or to compare, costs no answer', async () => {
  const s = await session('{}', true)
  let last
  for (let i = 0; i < 3; i++) last = await s.call(bash('ls'), fine('same'))
  assert.ok(isTold(last))
  const odd = { ref: 2, result: { big: 1n } }   // JSON cannot hold it
  assert.equal(await s.call({ tool: 'mcp__x__y' }, odd), odd)
})
