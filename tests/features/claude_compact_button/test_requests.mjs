// The add-on's half of what Ants asks a session. Contracts: spec.md beside this
// file (ANTS-7212), INV-1 to INV-3, ../claude_mcp_reconnect/spec.md (ANTS-6727) and
// ../claude_context_report/spec.md (ANTS-5174).
import assert from 'node:assert/strict'
import { spawnSync } from 'node:child_process'
import { readdir, readFile } from 'node:fs/promises'
import { test } from 'node:test'
import { setImmediate as settle } from 'node:timers/promises'
import { fileURLToPath } from 'node:url'
import { register } from '../../../packaging/claude-mod/hooks/register.js'

const ME = 'c17cfddc-0438-4f68-b104-d728c37aedc9'
const OTHER = 'f437ba4c-7556-4b48-85ea-faf614592950'
const next = async e => e

async function session(answers = [], { toast = () => {} } = {}) {
  const { listen, noteCompact, noteState } = await import('../../../packaging/claude-mod/hooks/requests.js?' + Math.random())
  const seen = { spawned: [], attempts: 0, compacted: 0, commands: [], written: [], toasts: [], id: ME }
  let compactionGate
  let hear
  const $ = {
    plugin: { root: '/data/ants-terminal/claude-mod' },
    process: {
      spawn({ argv }) {
        seen.spawned.push(argv)
        const pieces = []
        let wake = () => {}
        hear = piece => { pieces.push(piece); wake() }
        return (async function* () {
          for (;;) {
            while (pieces.length) yield pieces.shift()
            await new Promise(resolve => { wake = resolve })
          }
        })()
      },
    },
    ui: toast && { toast: text => { seen.toasts.push(text); return toast(text) } },
    command: {
      run: async command => {
        seen.commands.push(command)
        if (command.args !== 'reconnect ants') throw new Error('unknown server')
        return { text: 'Reconnected to ants' }
      },
    },
    fs: { write: async (path, text) => { if (seen.isFull) throw new Error('ENOSPC'); seen.written.push({ path, answer: JSON.parse(text) }) } },
    session: {
      id: async () => seen.id,
      usage: async ({ breakdown }) => ({ context: { window: 200000, breakdown: breakdown === 'summary' ? BREAKDOWN : undefined } }),
      compact: async () => {
        seen.attempts++
        await compactionGate
        const answer = answers.shift()
        if (typeof answer === 'string') throw new Error(answer)
        if (answer) return answer
        seen.compacted++
        return {}
      },
    },
  }
  await listen($, {}, next)
  return {
    seen,
    holdCompaction() {
      let release
      compactionGate = new Promise(resolve => { release = resolve })
      return async () => {
        release()
        compactionGate = undefined
        await settle()
      }
    },
    hear: async (text, stream = 'stdout') => { hear({ stream, text }); await settle() },
    compactedBy: async (trigger, agentId) => { await noteCompact($, { trigger, agentId }, next) },
    become: async status => { await noteState($, { status }, next); await settle() },
  }
}

test('Inv1 only its own id compacts a session', async () => {
  const s = await session()
  await s.hear('compact ' + OTHER + '\n')
  await s.hear("tail: cannot open '" + ME + "'\ncompact " + ME + '\n', 'stderr')
  assert.equal(s.seen.compacted, 0)
  await s.hear('compact ' + OTHER + '\n' + ME + '\ncompact ' + ME.slice(0, 9))
  await s.hear(ME.slice(9))
  assert.equal(s.seen.compacted, 0, 'the line has not ended yet')
  await s.hear('\n')
  assert.equal(s.seen.compacted, 1)
  await s.become('idle')
  assert.equal(s.seen.compacted, 1, 'one request compacts once')
  assert.equal(s.seen.spawned.length, 1)
  assert.equal(s.seen.spawned[0].at(-1), '/data/ants-terminal/claude-mod/../session-requests')
})

test('Inv2 a request made during a turn waits for its end', async () => {
  const s = await session([BUSY, BUSY])
  await s.hear('compact ' + ME + '\n')
  await s.become('waiting')
  assert.equal(s.seen.compacted, 0)
  await s.become('idle')
  assert.equal(s.seen.compacted, 0, 'still refused')
  await s.become('idle')
  assert.equal(s.seen.compacted, 1)
  assert.deepEqual(s.seen.toasts, [], 'a busy turn is retried silently')
})

const BUSY = 'a turn is running (x); call it later'

test('Inv2 a running compaction meets duplicate requests', async () => {
  const s = await session()
  const release = s.holdCompaction()
  await s.hear('compact ' + ME + '\n')
  assert.equal(s.seen.attempts, 1, 'the first compaction started')
  await s.hear('compact ' + ME + '\n')
  await s.become('idle')
  await release()
  await s.become('idle')
  assert.equal(s.seen.attempts, 1, 'a duplicate during compaction starts nothing and leaves nothing waiting')
  assert.equal(s.seen.compacted, 1, 'the first compaction finished')
  await s.hear('compact ' + ME + '\n')
  assert.equal(s.seen.compacted, 2, 'a later request starts a new compaction')
})

test('Inv2 overlapping idle events retry a waiting request once', async () => {
  const s = await session([BUSY])
  await s.hear('compact ' + ME + '\n')
  await Promise.all([s.become('idle'), s.become('idle')])
  assert.equal(s.seen.compacted, 1, 'both idle events share the same retry')
})

test('Inv2 a waiting request never reaches another chat', async () => {
  const s = await session([BUSY])
  await s.hear('compact ' + ME + '\n')
  s.seen.id = OTHER   // /clear, or /resume
  await s.become('idle')
  assert.equal(s.seen.compacted, 0)
})

test('Inv2 a compaction that came first meets the request', async () => {
  const s = await session([BUSY])
  await s.hear('compact ' + ME + '\n')
  await s.compactedBy('auto')
  await s.become('idle')
  assert.equal(s.seen.compacted, 0)

  const kept = await session([BUSY])
  await kept.hear('compact ' + ME + '\n')
  await kept.compactedBy('precompute')          // nothing is compacted yet
  await kept.compactedBy('auto', 'some-agent')  // another transcript
  await kept.become('idle')
  assert.equal(kept.seen.compacted, 1)
})

test('Inv2 any other refusal is reported once and drops the request', async () => {
  const s = await session([BUSY, 'not available\r\nin this session: ' + 'x'.repeat(200)])
  await s.hear('compact ' + ME + '\n')
  await s.become('idle')
  await s.become('idle')
  assert.equal(s.seen.compacted, 0, 'a refused retry leaves nothing waiting')
  assert.deepEqual(s.seen.toasts, ['Ants could not compact this chat: not available in this session: ' + 'x'.repeat(169)])
})

test('Inv2 a skipped compaction reports its reason or a fallback', async () => {
  const s = await session([{ skip: 'chat is too short' }, { skip: '' }])
  await s.hear('compact ' + ME + '\n')
  await s.become('idle')
  await s.hear('compact ' + ME + '\n')
  assert.equal(s.seen.attempts, 2, 'a skip drops the request and a later request still runs')
  assert.deepEqual(s.seen.toasts, [
    'Ants could not compact this chat: chat is too short',
    'Ants could not compact this chat: compaction was skipped',
  ])
})

test('Inv2 a missing or failing toast leaves the listener working', async () => {
  for (const toast of [null, () => { throw new Error('UI unavailable') }, async () => { throw new Error('UI unavailable') }]) {
    const s = await session([BUSY, 'compaction refused'], { toast })
    await s.hear('compact ' + ME + '\n')
    await s.become('idle')
    await s.hear('compact ' + ME + '\n')
    assert.equal(s.seen.compacted, 1, 'a fresh request works after the refusal even without a toast')
  }
})

const BREAKDOWN = {
  rawMaxTokens: 200000,
  autoCompactThreshold: 160000,
  categories: [{ id: 'messages', name: 'Messages', color: 'x', isDeferred: false, kind: 'used', tokens: 9 }],
  memoryFiles: [{ path: '/home/me/CLAUDE.md', type: 'User', tokens: 3 }],
  messageBreakdown: {
    toolResultTokens: 5, toolCallsByType: [{ name: 'Read', callTokens: 1, resultTokens: 4, last: 'chat text' }],
    later: 'chat text',
  },
}

test('Ants5174 the asked session writes down what fills it', async () => {
  const s = await session()
  await s.hear('context ' + OTHER + ' 7\ncontext ' + ME + '\n')
  assert.equal(s.seen.written.length, 0, 'another session, or no question')
  await s.hear('context ' + ME + ' 8\n')
  assert.deepEqual(s.seen.written, [{
    path: '/data/ants-terminal/claude-mod/../contexts/' + ME + '.window', answer: 200000,
  }, {
    path: '/data/ants-terminal/claude-mod/../contexts/' + ME + '.json',
    answer: {
      ask: '8', window: 200000, autoCompactAt: 160000,
      categories: [{ id: 'messages', kind: 'used', tokens: 9 }],
      messages: { toolResultTokens: 5, toolCallsByType: [{ name: 'Read', callTokens: 1, resultTokens: 4 }] },
    },
  }])
  assert.equal(s.seen.compacted, 0)
})

test('Ants5174 a chat tells its window at the end of each turn', async () => {
  const s = await session()
  await s.become('busy')
  assert.deepEqual(s.seen.written, [])
  await s.become('idle')
  const told = { path: '/data/ants-terminal/claude-mod/../contexts/' + ME + '.window', answer: 200000 }
  assert.deepEqual(s.seen.written, [told])
  s.seen.isFull = true
  await s.become('idle')
  s.seen.isFull = false
  await s.become('idle')
  assert.deepEqual(s.seen.written, [told, told])
})

test('Ants6727 every session reconnects, when it is asked', async () => {
  const s = await session()
  await s.hear('reconn')
  assert.deepEqual(s.seen.commands, [])
  await s.hear('ect\nreconnect now\nmcp\n')
  assert.deepEqual(s.seen.commands, [{ command: 'mcp', args: 'reconnect ants' }])
  await s.hear('reconnect\nreconnect\n')
  assert.equal(s.seen.commands.length, 2, 'two windows asking together count as one')
  assert.equal(s.seen.compacted, 0)
})

// Else no session hides secrets, and nothing says so.
test('Ants5174 Claude Code can load every file', async () => {
  const folder = new URL('../../../packaging/claude-mod/hooks/', import.meta.url)
  const files = (await readdir(folder)).filter(name => name.endsWith('.js'))
  assert.ok(files.length > 3)
  for (const name of files) {
    const code = (await readFile(new URL(name, folder), 'utf8')).replace(/^\s*\/\/.*$/gm, '')
    assert.doesNotMatch(code, /=\s*(async\s*)?(function\s*\w*\s*)?(\(\s*)?\$\s*[,)=]/, name)
    // It wants every call spelled $.noun.event(...): $.ui?.toast is refused too.
    assert.doesNotMatch(code, /\$\.(?!plugin\.root\b)\w+\b(?!\.\w+\()/, name)
  }
})

// Claude Code's own check reads the files as a session would, without a chat.
test('Claude Code accepts the add-on', t => {
  const { error, status, stdout, stderr } = spawnSync('claude',
    ['plugin', 'validate', fileURLToPath(new URL('../../../packaging/claude-mod', import.meta.url))],
    { encoding: 'utf8', timeout: 30000 })
  if (error?.code === 'ENOENT') return t.skip('Claude Code is not installed here')
  assert.equal(status, 0, stdout + stderr)
})

test('Inv3 each event is hooked once', () => {
  const events = []
  register((name, only) => { events.push(name + (only.tool ?? '')); return { catch() {} } })
  assert.deepEqual(events, [...new Set(events)])
  assert.ok(events.includes('tool.call') && events.includes('session.state'))
})
