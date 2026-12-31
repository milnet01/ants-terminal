// ANTS-8109 — how the add-on lets the user answer a permission question from
// Ants's notice, run through register.js. Contract: spec.md beside this file.
import assert from 'node:assert/strict'
import { webcrypto } from 'node:crypto'
import { test } from 'node:test'
import { register } from '../../../packaging/claude-mod/hooks/register.js'

globalThis.crypto ??= webcrypto   // Claude Code has it; Node 18, on GitHub's machines, does not
const hooks = {}
let clock = 0
register((event, ...rest) => { hooks[event] = rest.at(-1); return { catch: () => {} } })
const settle = () => new Promise(done => setTimeout(done, 5))
const ASKED = {
  session_id: 'c17cfddc-0438-4f68-b104-d728c37aedc9', cwd: '/home/u/app', tool_name: 'Bash',
  tool_input: { command: 'make' },
}

// Asks one question. hear() is what Ants's file then says; `below` is what the
// hooks in the user's settings answer.
function ask({ e = {}, below = {}, broken = false, heard = true, env = '' } = {}) {
  const seen = { sent: [], listening: 0, order: [] }
  const pieces = []
  let wake = () => {}
  const $ = {
    env: { get: async name => name === 'HOME' ? '/home/u' : undefined },
    plugin: { root: '/data/claude-mod' },
    session: { cwd: async () => '/home/u/app' },
    ui: { log: () => {} },
    fs: {
      stat: async path => env && path === '/home/u/app' ? { kind: 'directory', mtimeMs: ++clock, size: 1 }
        : env && path === '/home/u/app/.env' ? { kind: 'file', mtimeMs: ++clock, size: 1 }
          : Promise.reject(new Error('ENOENT')),
      list: async () => [{ name: '.env' }],
      read: async () => env,
    },
    process: {
      run: async (argv, { stdin }) => {
        if (broken) throw new Error('ENOENT')
        seen.order.push('sent')
        seen.sent.push({ argv, question: JSON.parse(stdin) })
        return { exitCode: heard ? 0 : 1 }
      },
      spawn: ({ argv }) => {
        seen.argv = argv
        return (async function* () {
          seen.listening++
          try {
            for (;;) {
              while (pieces.length) yield pieces.shift()
              await new Promise(resolve => { wake = resolve })
            }
          } finally { seen.listening-- }
        })()
      },
    },
  }
  const next = async () => { seen.order.push('settings'); return below }
  const answer = hooks['classic.PermissionRequest']($, { ...ASKED, ...e }, next)
  // Claude Code skips a hook that fails, and the question stands.
  const outcome = answer.catch(() => 'skipped')
  return {
    seen, outcome, $,
    token: () => seen.sent[0].question.ants_permission,
    hear: async (text, stream = 'stdout') => { pieces.push({ stream, text }); wake(); await settle() },
  }
}

test('INV-1 the question goes to Ants with a token of its own', async () => {
  const one = ask(), two = ask()
  await settle()
  const { argv, question } = one.seen.sent[0]
  assert.deepEqual(argv, ['/home/u/.config/ants-terminal/hooks/claude-forward.sh', '--must-arrive'])
  assert.match(one.token(), /^[0-9a-f-]{36}$/)
  assert.notEqual(one.token(), two.token())
  assert.deepEqual(question, { ants_permission: one.token(), ...ASKED })
  assert.equal(one.seen.argv.at(-1), '-q', 'Ants would count it as a session')
})

test('INV-1 only the line that names the question answers it, whole', async () => {
  const q = ask()
  await settle()
  await q.hear('answer 00000000-0000-0000-0000-000000000000 allow\nreconnect\n')
  await q.hear('answer ' + q.token() + ' allow\n', 'stderr')
  await q.hear('answer ' + q.token() + ' al')
  assert.equal(q.seen.listening, 1, 'something else was taken for the answer')
  await q.hear('low\n')
  assert.deepEqual(await q.outcome, { decision: { behavior: 'allow' } })
  assert.equal(q.seen.listening, 0, 'the listener was left running')
})

test('INV-5 a refusal stops Claude', async () => {
  const q = ask()
  await settle()
  await q.hear('answer ' + q.token() + ' deny\n')
  const { decision } = await q.outcome
  assert.equal(decision.behavior, 'deny')
  assert.equal(decision.interrupt, true)
})

test('INV-3 "none" and an unknown word decide nothing', async () => {
  for (const word of ['none', 'yes']) {
    const below = { stopReason: 'x' }
    const q = ask({ below })
    await settle()
    await q.hear('answer ' + q.token() + ' ' + word + '\n')
    assert.equal(await q.outcome, below, word)
    assert.equal(q.seen.listening, 0)
  }
})

test('INV-4 the hooks in the settings go first, and may decide', async () => {
  const q = ask()
  await settle()
  assert.deepEqual(q.seen.order, ['settings', 'sent'])
  for (const below of [{ decision: { behavior: 'deny' } }, { block: 'no' }, { preventContinuation: true }]) {
    const settled = ask({ below })
    assert.equal(await settled.outcome, below)
    assert.equal(settled.seen.sent.length, 0)
  }
})

test('INV-4 a question, a plan and a failure stay on the screen', async () => {
  for (const tool_name of ['AskUserQuestion', 'ExitPlanMode']) {
    const q = ask({ e: { tool_name } })
    assert.deepEqual(await q.outcome, {})
    assert.equal(q.seen.sent.length, 0, tool_name)
  }
  assert.equal(await ask({ broken: true }).outcome, 'skipped')
  const unheard = ask({ heard: false })
  assert.deepEqual(await unheard.outcome, {})
  assert.equal(unheard.seen.argv, undefined, 'nobody can end this listener')
})

test('INV-2 a long input is cut, and the file it names stays', async () => {
  const q = ask({ e: { tool_name: 'Write', tool_input: { file_path: '/a/b.txt', content: 'x'.repeat(5000), more: ['y'.repeat(5000)] } } })
  await settle()
  const { tool_input } = q.seen.sent[0].question
  assert.equal(tool_input.file_path, '/a/b.txt')
  assert.equal(tool_input.content.length, 1000)
  assert.equal(tool_input.more, null)
})

test('INV-2 a secret in the command does not leave Claude Code', async () => {
  const value = 'correct horse battery staple 42'
  const q = ask({ env: 'PASSPHRASE="' + value + '"\n', e: { tool_input: { command: 'login ' + value } } })
  await settle()
  const { command } = q.seen.sent[0].question.tool_input
  assert.equal(command.includes(value), false, command)
  assert.match(command, /^login \{\{ants-secret:/)
})

test('INV-1 a tool that has run was allowed on the screen, so Ants is told', async () => {
  const tool_input = { command: 'make once' }   // the other tests leave questions open
  const q = ask({ e: { tool_input } })
  await settle()
  const ran = (event, e) => hooks[event](q.$, { ...ASKED, tool_input, ...e }, async () => 'below')
  assert.equal(await ran('classic.PostToolUse', { tool_input: { command: 'ls' } }), 'below')
  assert.equal(q.seen.sent.length, 1, 'another command ended it')
  assert.equal(await ran('classic.PostToolUseFailure', {}), 'below')
  await ran('classic.PostToolUse', {})
  await settle()
  assert.deepEqual(q.seen.sent.slice(1).map(sent => sent.question), [{ ants_permission: q.token(), answered: true }])
})
