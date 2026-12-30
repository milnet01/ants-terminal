// ANTS-7225 — INV-1, INV-2 and INV-6 to INV-10: register.js run against a
// stand-in for Claude Code's $ and on().
// Contract: docs/specs/ANTS-7225-secret-masking-mod.md § 3. Every key here is made up.
import assert from 'node:assert/strict'
import { execFileSync } from 'node:child_process'
import { cpSync, mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { join } from 'node:path'
import { after, test } from 'node:test'
import { fileURLToPath, pathToFileURL } from 'node:url'

const MOD = fileURLToPath(new URL('../../../packaging/claude-mod', import.meta.url))
const scratch = mkdtempSync(join(tmpdir(), 'ants-claude-mod-'))
after(() => rmSync(scratch, { recursive: true, force: true }))

const ROOT = '/home/u/app', CWD = ROOT + '/pkg/web'
const CONFIG = '/home/u/.config/ants-terminal/config.json'
const PLAIN = 'zebra-4417-quartz'                  // DEMO_TOKEN
const HARSH = `it's "a" $x; b\nc`                   // HARSH_KEY
const VALUES = [PLAIN, HARSH, JSON.stringify(HARSH).slice(1, -1), encodeURIComponent(HARSH), 'q#ss w0rd']
const DOORS = ['prompt', 'command', 'tool-result', 'tool-message', 'delivery', 'attachment', 'hook-context', 'note',
  'compaction', 'notice', 'queue']

let copies = 0
let clock = 1_000_000
Date.now = () => clock

// One session: its files, the mod loaded fresh, and fire() to raise an event.
async function session(more = {}) {
  const files = new Map(Object.entries({
    [CONFIG]: '{}',
    [ROOT + '/.git']: 'gitdir: /home/u/main/.git/worktrees/app\n',
    [ROOT + '/.env']: 'DEMO_TOKEN=' + PLAIN + '\nHARSH_KEY="it\'s \\"a\\" \\$x; b\\nc"\n',
    [CWD + '/.env.local']: "WEB_PASS='q#ss w0rd'\n",
    [CWD + '/.env.example']: 'SAMPLE_TOKEN=not-a-real-value\n',
    '/home/u/other/.env': 'OTHER_TOKEN=elsewhere-771\n',
    ...more,
  }))
  const times = new Map()
  const logs = []
  const enoent = path => { throw new Error(path + ' failed: ENOENT') }
  const isFolder = path => [...files.keys()].some(f => f.startsWith(path + '/'))
  const $ = {
    env: { get: async name => ({ HOME: '/home/u' })[name] },
    session: { cwd: async () => CWD, repo: async () => ({ root: '/home/u/main' }) },
    ui: { log: text => { logs.push(text) } },
    fs: {
      stat: async path => files.has(path) ? { kind: 'file', size: files.get(path).length, mtimeMs: times.get(path) ?? 1 }
        : isFolder(path) ? { kind: 'directory', size: 0, mtimeMs: times.get(path) ?? 1 } : enoent(path),
      list: async path => [...files.keys()].filter(f => f.slice(0, f.lastIndexOf('/')) === path)
        .map(f => ({ name: f.slice(path.length + 1) })),
      read: async path => files.get(path) ?? enoent(path),
    },
  }
  const dir = join(scratch, String(++copies))
  cpSync(MOD, dir, { recursive: true })
  const { register } = await import(pathToFileURL(join(dir, 'hooks/register.js')).href)
  const hooks = {}
  register((event, hook) => {
    if (typeof hook !== 'function') return   // for one tool only, and not the masking's
    hooks[event] = { hook }
    return { catch: handler => { hooks[event].failed = handler } }
  })
  // As Claude Code runs a hook: the .catch answers for one that throws, and
  // next, called again there, gives what it gave before.
  const fire = async (event, e, bottom) => {
    let past
    const next = async given => { next.called = true; return past ??= bottom(given) }
    next.called = false
    try { return await hooks[event].hook($, e, next) }
    catch (error) {
      if (!hooks[event].failed) return next.called ? past : next(e)
      return hooks[event].failed($, e, next)
    }
  }
  const row = async (e) => {
    let stored
    await fire('session.append', e, given => (stored = given, { message: given.message, uuid: 'u' }))
    return stored
  }
  // The call's answer, and the input the tool ran on (undefined: it did not).
  const call = async (e, answer = { result: { ok: true } }) => {
    let ran
    const out = await fire('tool.call', { tool_use_id: 't1', ...e }, given => (ran = given, answer))
    return { out, ran }
  }
  return { $, files, times, logs, fire, row, call }
}

const noValue = (what, where) => {
  const text = typeof what === 'string' ? what : JSON.stringify(what) ?? ''
  for (const value of VALUES) assert.ok(!text.includes(value), where + ' holds a value: ' + text)
}
const userRow = (door, text, more = {}) =>
  ({ door, origin: { kind: 'composer' }, uuid: 'u1', message: { type: 'user', role: 'user', content: [{ type: 'text', text }] }, ...more })

test('INV-1: no row but a response reaches the conversation with a value in it', async () => {
  const s = await session()
  const forms = PLAIN + ' ' + JSON.stringify({ k: HARSH }) + ' ?q=' + encodeURIComponent(HARSH)
  const hidden = '{{ants-secret:DEMO_TOKEN}} {"k":"{{ants-secret:HARSH_KEY-json}}"} ?q={{ants-secret:HARSH_KEY-url}}'
  const image = { type: 'image', source: { type: 'base64', media_type: 'image/png', data: PLAIN } }
  const content = t => [
    { type: 'text', text: 'see ' + t }, image,
    { type: 'tool_result', tool_use_id: 't', content: t },
    { type: 'tool_result', tool_use_id: 't2', is_error: true, content: [{ type: 'text', text: t }, image] },
  ]
  for (const door of DOORS) {
    for (const agentId of [undefined, 'helper']) {
      const e = t => ({ door, origin: { kind: 'tool', tool: 'Bash' }, uuid: 'u', ...(agentId ? { agentId } : {}),
        message: { type: 'user', role: 'user', content: content(t), data: { deep: [t, 7, null] } } })
      assert.deepEqual(await s.row(e(forms)), e(hidden), door)
      const plain = e('nothing here')
      assert.equal(await s.row(plain), plain, door + ': a row with no secret was rebuilt')
    }
  }
  const response = userRow('response', PLAIN)
  assert.equal(await s.row(response), response)
  assert.deepEqual(s.logs, ['Ants hid DEMO_TOKEN from Claude.', 'Ants hid HARSH_KEY from Claude.'])
})

test('INV-1: a file attached with a picture is hidden too', async () => {
  const s = await session()
  assert.deepEqual(await s.fire('prompt.attachment', {}, () => ({ text: 'k=' + PLAIN })), { text: 'k={{ants-secret:DEMO_TOKEN}}' })
  const none = { text: null }
  assert.equal(await s.fire('prompt.attachment', {}, () => none), none)
})

test('INV-1: a value first recognised late in a row is hidden in all of it', async () => {
  const s = await session()
  const K = 'Zq8fK2mNv7Xw3PbL9dRt'
  const row = await s.row({ ...userRow('tool-result', 'sent ' + K),
    message: { type: 'user', role: 'user', content: [{ type: 'text', text: 'sent ' + K }, { type: 'text', text: 'api_token=' + K }] } })
  assert.ok(!JSON.stringify(row).includes(K))
  const L = 'Hq8fK2mNv7Xw3PbL9dRs'
  const { out } = await s.call({ tool: 'x' }, { result: { oldString: L, originalFile: 'api_token=' + L }, text: L })
  assert.ok(!JSON.stringify(out).includes(L))
  // Text beside a type is text; a picture's bytes are not.
  const kinds = { result: [{ data: PLAIN, mimeType: 'text/plain' }, { data: PLAIN, mimeType: 'image/png' }] }
  assert.deepEqual((await s.call({ tool: 'x' }, kinds)).out.result.map(x => x.data), ['{{ants-secret:DEMO_TOKEN}}', PLAIN])
})

test('INV-2: the tool\'s own record is hidden, and one with no secret is untouched', async () => {
  const s = await session()
  const answer = out => ({ result: { stdout: out, stderr: '', interrupted: false }, ref: 3, text: out })
  const { out } = await s.call({ tool: 'Bash', command: 'show' }, answer('t=' + PLAIN))
  assert.deepEqual(out.result, { stdout: 't={{ants-secret:DEMO_TOKEN}}', stderr: '', interrupted: false })
  assert.equal(out.context.length, 1)
  assert.match(out.context[0], /stand-in/)
  const plain = answer('fine')
  assert.equal((await s.call({ tool: 'Bash', command: 'ls' }, plain)).out, plain)
  // Told once in each loop.
  assert.equal((await s.call({ tool: 'Bash', command: 'show' }, answer(PLAIN))).out.context, undefined)
  assert.equal((await s.call({ tool: 'Bash', command: 'show', agentId: 'h' }, answer(PLAIN))).out.context.length, 1)
  // A failed call's record is left to its row, but Claude is told.
  const failed = { isError: true, result: 'Error: ' + PLAIN, text: 'Error: ' + PLAIN }
  const told = (await s.call({ tool: 'Bash', command: 'x', agentId: 'h2' }, failed)).out
  assert.equal(told.result, failed.result)
  assert.equal(told.context.length, 1)
})

test('INV-6: a value the shell would read as its own is refused, a plain one goes in', async () => {
  for (const bad of ['a b c d e', "ab'cdefgh", 'ab"cdefgh', 'ab$cdefgh', 'ab;cdefgh', 'ab\ncdefgh', 'ab\x60cdefgh', 'ab&cdefgh']) {
    const s = await session()
    await s.row(userRow('prompt', 'x'))
    s.files.set(ROOT + '/.env', 'BAD_KEY=' + JSON.stringify(bad).replace(/\$/g, '\\$'))
    s.times.set(ROOT + '/.env', 2)
    const { out, ran } = await s.call({ tool: 'Bash', command: 'curl -H "k: {{ants-secret:BAD_KEY}}" h' })
    assert.equal(ran, undefined, 'it ran with ' + JSON.stringify(bad))
    assert.match(out.deny, /\{\{ants-secret:BAD_KEY\}\}/)
    assert.match(out.deny, /BAD_KEY/)
    assert.ok(!out.deny.includes(bad))
  }
  // The refusal's own way to load the value gives that very value in a shell.
  const folder = join(scratch, "it's $(id)")
  mkdirSync(folder)
  for (const [line, value] of [['DB_PASSWORD=Qw7x&hunter2zz', 'Qw7x&hunter2zz'], ['export DB_PASSWORD = abc$def12 ghi  # it\'s', 'abc$def12 ghi'],
    ["DB_PASSWORD='p#s\"s w0rd$1' # it's", 'p#s"s w0rd$1'], ['DB_PASSWORD="p#ss w\'rd;1"', "p#ss w'rd;1"], ['DB_PASSWORD=back\\slash/&1\r', 'back\\slash/&1']]) {
    const text = 'BROKEN=a b\nMY_DB_PASSWORD=wrong-one-1\n' + line + '\n'
    writeFileSync(folder + '/.env', text)
    const s = await session({ [folder + '/.env']: text })
    s.$.session.cwd = async () => folder
    const { out } = await s.call({ tool: 'Bash', command: 'x "{{ants-secret:DB_PASSWORD}}"' })
    const load = /V="\$\(sed .*\)"/.exec(out.deny)?.[0]
    assert.ok(load, out.deny)
    assert.equal(execFileSync('sh', ['-c', load + '; printf %s "$V"'], { encoding: 'utf8' }), value)
    assert.ok(!/V=/.test((await s.call({ tool: 'PowerShell', command: 'x "{{ants-secret:DB_PASSWORD}}"' })).out.deny))
  }
  // A file's name is not trusted to be plain.
  const odd = await session({ [ROOT + '/.env.a\nb']: 'ODD_KEY=ab&cd12345' })
  assert.ok(!/[\n]|V=/.test((await odd.call({ tool: 'Bash', command: 'x {{ants-secret:ODD_KEY}}' })).out.deny))

  const s = await session()
  const { ran, out } = await s.call({ tool: 'Bash', command: 'curl -H "k: {{ants-secret:DEMO_TOKEN}}" h', timeout: 5 })
  assert.deepEqual(ran, { tool_use_id: 't1', tool: 'Bash', command: 'curl -H "k: ' + PLAIN + '" h', timeout: 5 })
  assert.equal(out.context, undefined)
  // PowerShell reads @ and , outside quotes.
  s.files.set(ROOT + '/.env', 'AT_KEY=user@host,x')
  s.times.set(ROOT + '/.env', 3)
  assert.equal((await s.call({ tool: 'Bash', command: 'x {{ants-secret:AT_KEY}}' })).ran.command, 'x user@host,x')
  assert.ok((await s.call({ tool: 'PowerShell', command: 'x {{ants-secret:AT_KEY}}' })).out.deny)
})

test('INV-7: a value goes only where it already is, and into no command that publishes', async () => {
  const s = await session({ [ROOT + '/holds.txt']: 'k ' + PLAIN })
  const S = '{{ants-secret:DEMO_TOKEN}}'
  const kept = async e => {
    const { ran, out } = await s.call(e)
    assert.deepEqual(ran, { tool_use_id: 't1', ...e })
    assert.equal(out.context?.length, 1, JSON.stringify(e))
    assert.match(out.context[0], /\{\{ants-secret:[A-Z_a-z0-9-]+\}\} stayed as written/)
  }
  await kept({ tool: 'Write', file_path: ROOT + '/README.md', content: S })
  await kept({ tool: 'Write', file_path: '/home/u/other/.env', content: 'A=' + S })
  await kept({ tool: 'Write', file_path: ROOT + '/.env.example', content: 'A=' + S })
  await kept({ tool: 'mcp__x__send', body: { text: S } })
  await kept({ tool: 'Bash', command: 'echo {{ants-secret:NOT_KNOWN}}' })
  for (const command of ['git commit -m "' + S + '"', 'cd x && git commit -m ' + S, 'git -C x commit -m ' + S,
    'git -c a.b=c --no-pager tag -m ' + S + ' v1', 'git \\\n commit -m ' + S, 'gh pr create --body ' + S,
    'gh pr comment 3 --body ' + S,
    'git -c user.name="A B" commit -m ' + S, 'git -C $(git rev-parse --show-toplevel) commit -m ' + S, "bash -c 'git commit -m " + S + "'",
    'git --git-dir /srv/r --work-tree /srv/w commit -m ' + S, '(/usr/bin/git commit -m ' + S + ')', 'gh -R a/b issue create -t ' + S, 'gh api x -f body=' + S])
    await kept({ tool: 'Bash', command })
  const goesIn = async (e, field) => assert.ok((await s.call(e)).ran[field].includes(PLAIN), JSON.stringify(e))
  await goesIn({ tool: 'Edit', file_path: ROOT + '/holds.txt', old_string: S, new_string: 'x' }, 'old_string')
  await goesIn({ tool: 'Edit', file_path: ROOT + '/pkg/../holds.txt', old_string: 'x', new_string: S }, 'new_string')
  await goesIn({ tool: 'Write', file_path: CWD + '/.env.local', content: 'A=' + S }, 'content')
  await goesIn({ tool: 'Bash', command: 'git push https://x:' + S + '@h/r' }, 'command')
  await goesIn({ tool: 'Bash', command: 'ls .git; ./tag-it --notes-file commit.txt ' + S }, 'command')
  const from = performance.now()
  await s.call({ tool: 'Bash', command: 'git --no-pager '.repeat(20_000) + 'status ' + S })
  assert.ok(performance.now() - from < 2000)
})

test('INV-8: a failure hides rather than shows, but for the user\'s own words', async () => {
  const s = await session()
  s.$.session.cwd = async () => { throw new Error('broken: ' + PLAIN) }
  const blocked = await s.row({ ...userRow('tool-result', PLAIN), origin: { kind: 'tool', tool: 'Bash' } })
  noValue(blocked, 'a row that failed')
  assert.match(blocked.message.content[0].text, /could not check.*mask_secrets/s)
  const queued = await s.row({ ...userRow('queue', PLAIN), origin: { kind: 'task-notification' } })
  noValue(queued, 'a machine-made row that failed')
  const own = userRow('prompt', 'mine ' + PLAIN)
  assert.equal(await s.row(own), own)
  assert.equal(s.logs.length, 1)
  noValue(s.logs, 'the log')
  noValue(await s.fire('prompt.attachment', {}, () => ({ text: PLAIN })), 'an attachment that failed')
  const after = await s.call({ tool: 'Bash', command: 'show' }, { result: { stdout: PLAIN }, text: PLAIN })
  assert.ok(after.ran)
  assert.match(after.out.deny, /did run/)
  noValue(after.out, 'a call that failed after it ran')
  const before = await s.call({ tool: 'Bash', command: 'x {{ants-secret:DEMO_TOKEN}}' })
  assert.equal(before.ran, undefined)
  assert.match(before.out.deny, /Nothing ran/)
})

test('INV-9: nothing the mod writes holds a value', async () => {
  const s = await session()
  const answer = { result: { stdout: VALUES.join(' ') }, text: VALUES.join(' ') }
  for (const label of ['DEMO_TOKEN', 'HARSH_KEY', 'WEB_PASS'])
    for (const e of [{ tool: 'Bash', command: 'x {{ants-secret:' + label + '}}' }, { tool: 'Bash', command: 'git commit -m {{ants-secret:' + label + '}}' },
      { tool: 'Write', file_path: ROOT + '/a', content: '{{ants-secret:' + label + '}}' }])
      noValue((await s.call(e, answer)).out, JSON.stringify(e))
  assert.ok(s.logs.length >= 3)
  noValue(s.logs, 'the log')
})

test('INV-10: the switch works in a running session', async () => {
  const s = await session()
  const set = text => { s.files.set(CONFIG, text); s.times.set(CONFIG, clock); clock += 1001 }
  const shown = async () => (await s.row(userRow('prompt', PLAIN))).message.content[0].text
  assert.equal(await shown(), '{{ants-secret:DEMO_TOKEN}}')
  set('{"claude.mask_secrets": false}')
  assert.equal(await shown(), PLAIN)
  const { ran, out } = await s.call({ tool: 'Bash', command: 'x {{ants-secret:DEMO_TOKEN}}' }, { result: { stdout: PLAIN } })
  assert.equal(ran.command, 'x ' + PLAIN)
  assert.equal(out.result.stdout, PLAIN)
  set('{"claude.mask')   // caught half-written
  assert.equal(await shown(), PLAIN)
  set('{"claude.mask_secrets": true}')
  assert.equal(await shown(), '{{ants-secret:DEMO_TOKEN}}')
  // The clock set back an hour.
  s.files.set(CONFIG, '{"claude.mask_secrets": false}')
  clock -= 3_600_000
  assert.equal(await shown(), PLAIN)
})

test('§ 2.3: a .env file written or changed mid-session is read', async () => {
  const s = await session()
  const seen = async text => (await s.row(userRow('tool-result', text))).message.content[0].text
  assert.equal(await seen('late-value-881'), 'late-value-881')
  s.files.set(CWD + '/.env', 'LATE_TOKEN=late-value-881')
  s.times.set(CWD, 2)
  assert.equal(await seen('late-value-881'), '{{ants-secret:LATE_TOKEN}}')
  s.files.set(CWD + '/.env', 'LATE_TOKEN=late-value-882')
  s.times.set(CWD + '/.env', 2)
  assert.match(await seen('late-value-881 late-value-882'), /^\{\{ants-secret:LATE_TOKEN\}\} \{\{ants-secret:LATE_TOKEN-[0-9a-f]{6}\}\}$/)
  assert.equal(await seen('elsewhere-771 not-a-real-value'), 'elsewhere-771 not-a-real-value')
})

test('§ 6: a folder that cannot be listed costs only its own .env files', async () => {
  const s = await session()
  const list = s.$.fs.list
  s.$.fs.list = async path => { if (path === CWD) throw new Error('EACCES'); return list(path) }
  const text = async () => (await s.row(userRow('tool-result', PLAIN))).message.content[0].text
  assert.equal(await text(), '{{ants-secret:DEMO_TOKEN}}')
  assert.equal(await text(), '{{ants-secret:DEMO_TOKEN}}')
  assert.equal(s.logs.filter(line => line.includes(CWD)).length, 1)
})
