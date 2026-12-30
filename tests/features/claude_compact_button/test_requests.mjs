// The add-on's half of what Ants asks a session. Contracts: spec.md beside this
// file (ANTS-7212), INV-1 to INV-3, and ../claude_mcp_reconnect/spec.md (ANTS-6727).
import assert from 'node:assert/strict'
import { test } from 'node:test'
import { register } from '../../../packaging/claude-mod/hooks/register.js'

const ME = 'c17cfddc-0438-4f68-b104-d728c37aedc9'
const OTHER = 'f437ba4c-7556-4b48-85ea-faf614592950'
const next = async e => e
const settle = () => new Promise(done => setTimeout(done, 5))

// A session with the add-on: what the file says goes in by hear(). refusals are
// what Claude Code answers, in order, before it agrees.
async function session(refusals = []) {
  const { listen, noteCompact, noteState } = await import('../../../packaging/claude-mod/hooks/requests.js?' + Math.random())
  const seen = { spawned: [], compacted: 0, commands: [], id: ME }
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
    command: {
      run: async command => {
        seen.commands.push(command)
        if (command.args !== 'reconnect ants') throw new Error('unknown server')
        return { text: 'Reconnected to ants' }
      },
    },
    session: {
      id: async () => seen.id,
      compact: async () => {
        if (refusals.length) throw new Error(refusals.shift())
        seen.compacted++
        return {}
      },
    },
  }
  await listen($, {}, next)
  return {
    seen,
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
})

const BUSY = 'a turn is running (x); call it later'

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

test('Inv2 any other refusal drops the request', async () => {
  const s = await session(['not available in a headless session'])
  await s.hear('compact ' + ME + '\n')
  await s.become('idle')
  assert.equal(s.seen.compacted, 0)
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

test('Inv3 each event is hooked once', () => {
  const events = []
  register(name => { events.push(name); return { catch() {} } })
  assert.deepEqual(events, [...new Set(events)])
  assert.ok(events.includes('tool.call') && events.includes('session.state'))
})
