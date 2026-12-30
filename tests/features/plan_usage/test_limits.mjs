// Contract: spec.md beside this file (ANTS-5182), INV-1.
import assert from 'node:assert/strict'
import { test } from 'node:test'
import { register } from '../../../packaging/claude-mod/hooks/register.js'

const LIMITS = [{ kind: 'five_hour', percentUsed: 45, resetsAt: '2027-01-01T10:00:00.000Z' }]

async function measure(event, write) {
  const hooks = {}
  register((name, hook) => { hooks[name] = hook; return { catch() {} } })
  const $ = { plugin: { root: '/data/ants-terminal/claude-mod' }, fs: { write } }
  return hooks['session.measure']($, event, async e => ({ changed: e.changed }))
}

test('Inv1 the limits are written when they move', async () => {
  const written = []
  const write = async (path, text) => { written.push([path, JSON.parse(text)]) }
  const moved = { changed: ['context', 'rateLimits'], rateLimits: LIMITS }
  assert.deepEqual(await measure(moved, write), { changed: moved.changed })
  assert.deepEqual(written, [['/data/ants-terminal/claude-mod/../plan-usage.json', { rateLimits: LIMITS }]])

  await measure({ changed: ['context'], rateLimits: LIMITS }, write)
  await measure({ changed: ['rateLimits'], rateLimits: [] }, write)
  assert.equal(written.length, 1)
})

test('Inv1 a failed write stops nothing', async () => {
  const full = async () => { throw new Error('ENOSPC') }
  assert.deepEqual(await measure({ changed: ['rateLimits'], rateLimits: LIMITS }, full), { changed: ['rateLimits'] })
})
