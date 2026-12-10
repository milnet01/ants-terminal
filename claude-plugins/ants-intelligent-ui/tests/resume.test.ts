// Ants Terminal (ANTS-7912 INV-8): the Resume in new session button. A
// click runs the client once; a second click on the same block while that
// run is in flight runs nothing. The run is a stub that counts its calls
// and finishes when the test says.
import { expect, test } from 'claude-code/testing'

import { positionsOf, targetsOf, type Mark } from '../hooks/register'
import { RESUME_SH, resumeArgv, resumeBlock, resumeText, type ResumeTarget } from '../hooks/lib/resume'

type Ran = { exitCode: number; stdout?: string }
// A stub client: counts its runs, each finishing when finish() is called.
function stubClient() {
  const runs: { argv: readonly string[]; stdin: string }[] = []
  const pending: ((ran: Ran) => void)[] = []
  const run = (argv: readonly string[], init: { stdin: string }) => {
    runs.push({ argv, stdin: init.stdin })
    return new Promise<Ran>(resolve => pending.push(resolve))
  }
  const finish = (ran: Ran = { exitCode: 0 }) => pending.shift()?.(ran)
  return { run, runs, finish }
}
const block = (text: string, lang?: string): ResumeTarget => ({ kind: 'resume', text, ...(lang ? { lang } : {}) })
const at = { cache: '/c', bin: '/opt/ants/ants-terminal', cwd: '/w' }

test('INV-8: a second click on a block while its run is in flight runs nothing', async () => {
  const c = stubClient()
  const first = resumeBlock(c.run, { ...at, target: block('make test', 'sh') })
  expect(await resumeBlock(c.run, { ...at, target: block('make test', 'sh') })).toBe('Already starting')
  expect(c.runs.length).toBe(1)
  c.finish()
  expect(await first).toBe('Opened a new Claude tab')
  // The run ended: the next click runs again.
  const again = resumeBlock(c.run, { ...at, target: block('make test', 'sh') })
  expect(c.runs.length).toBe(2)
  c.finish()
  expect(await again).toBe('Opened a new Claude tab')
})

test('INV-8: the guard is per block, so another block on the same page runs at once', async () => {
  const c = stubClient()
  const a = resumeBlock(c.run, { ...at, target: block('ls') })
  const b = resumeBlock(c.run, { ...at, target: block('pwd') })
  expect(c.runs.length).toBe(2)
  c.finish()
  c.finish()
  expect([await a, await b]).toEqual(['Opened a new Claude tab', 'Opened a new Claude tab'])
})

test('INV-8: a run that fails clears the guard', async () => {
  let calls = 0
  const failing = () => {
    calls++
    return Promise.reject(new Error('no such file'))
  }
  expect(await resumeBlock(failing, { ...at, target: block('x') })).toBe('could not start a new Claude tab')
  expect(await resumeBlock(failing, { ...at, target: block('x') })).toBe('could not start a new Claude tab')
  expect(calls).toBe(2)
})

test('the block goes on stdin, never in the argv; the client gets the file, the folder, and the private umask', () => {
  const c = stubClient()
  void resumeBlock(c.run, { ...at, target: block('rm -rf "$HOME" $(touch x)') })
  expect(c.runs[0]!.stdin).toBe('rm -rf "$HOME" $(touch x)')
  expect(c.runs[0]!.argv).toEqual(resumeArgv('/c', '/opt/ants/ants-terminal', '/w'))
  expect(c.runs[0]!.argv.join(' ').includes('touch')).toBe(false)
  expect(RESUME_SH.startsWith('umask 077;')).toBe(true)
  expect(RESUME_SH).toContain('"$2" --claude-session "$f" --remote-cwd "$3"')
  expect(RESUME_SH).toContain('trap \'rm -f "$f"\' EXIT')
  expect(RESUME_SH).toContain('cat > "$f" || exit 4')
  c.finish()
})

test("the toast: 0 opened, 2 Ants' refusal text, 3 nothing listens, else a failure", () => {
  expect(resumeText({ exitCode: 0 })).toBe('Opened a new Claude tab')
  expect(resumeText({ exitCode: 2, stdout: '{"ok":false,"code":"busy","error":"another request is starting"}\n' })).toBe('Ants refused: another request is starting')
  expect(resumeText({ exitCode: 2, stdout: 'not json' })).toBe('Ants refused the request')
  expect(resumeText({ exitCode: 3 })).toContain('Ants Settings')
  expect(resumeText({ exitCode: 1 })).toBe('could not start a new Claude tab')
  expect(resumeText(null)).toBe('could not start a new Claude tab')
})

test("a resume mark is a button that becomes a resume target, left of the block's copy target", () => {
  const mark = (kind: string, x: number): Mark => ({ k: 't', p: 1, x, y: 0, w: 20, h: 10, s: 11, kind, code: 'make\n', lang: 'sh' } as unknown as Mark)
  const got = positionsOf([mark('copy', 60), mark('resume', 40)], 72)
  expect(got.buttons[0]).toEqual([
    { x0: 60, y0: 0, x1: 80, y1: 10, code: 'make', lang: 'sh' },
    { x0: 40, y0: 0, x1: 60, y1: 10, code: 'make', lang: 'sh', resume: true },
  ])
  const page = { width: 100, height: 20, columns: 10, rows: 1 }
  const targets = targetsOf({ items: [], blocks: [], buttons: got.buttons[0]! }, page, [])
  expect(targets.map(t => t.target)).toEqual([
    { kind: 'resume', text: 'make', lang: 'sh' },
    { kind: 'code', text: 'make', lang: 'sh' },
  ])
  expect(targets[0]!.rows[0]!.x1).toBeLessThan(targets[1]!.rows[0]!.x0)
})
