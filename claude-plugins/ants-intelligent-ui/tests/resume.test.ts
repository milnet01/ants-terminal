// Ants Terminal (ANTS-7912 INV-8): the Resume in new session button. A
// click runs the client once; a second click on the same block while that
// run is in flight runs nothing. The run is a stub that counts its calls
// and finishes when the test says.
import { expect, test } from 'claude-code/testing'

import { positionsOf, targetsOf, type Mark } from '../hooks/register'
import { markResumeBlocks, RESUME_PROMPT, RESUME_SH, resumeArgv, resumeBlock, resumeText, type ResumeTarget } from '../hooks/lib/resume'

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

// ANTS-7985: the button is only on a resume prompt's block, by Hearth's rule
// (HRTH-0294, tests/unit/resume-prompt.test.ts there). `offered`: whether the
// block opened after `before` gets the language the template looks for.
const offered = (before: string, language = '') => {
  const marked = markResumeBlocks(`${before}\`\`\`${language}\nx\n\`\`\``)
  return marked.split('\n').at(-3)!.endsWith('```resume')
}

test('a resume prompt is marked: by its language, or the paragraph before it', () => {
  expect(offered('', 'resume')).toBe(true)
  for (const before of [
    "Done. It's a good point for /clear. Resume prompt:\n\n", 'Intro.\n\n## Resume prompt\n\n',
    'Here is a **resume  prompt** for a fresh session:\n', '> Resume prompt:\n>\n> ', '1. Resume prompt:\n\n   ',
    '```batch 9``` is done. Resume prompt:\n\n', 'Resume prompt:\r\n\r\n',
    'This cleanup is done. A fresh session is the cheaper place to start batch 10:\n\n',
    'Good point to /clear. Paste this in the new session:\n\n', 'For a new Claude Code session:\n\n',
  ]) expect([before, offered(before)]).toEqual([before, true])
  expect(offered('Resume prompt:\n\n', 'bash')).toBe(true)
  expect(offered('Start the next session with:\n\n', 'text')).toBe(true)
})

test('any other block keeps its language', () => {
  for (const before of [
    '', 'Run this:\n\n', 'A resume prompt comes later.\n\nRun this:\n\n', 'I resumed the prompt.\n\n',
    '> Resume prompt earlier\n>\n> unrelated\n>\n> ', 'The session list is fresh. Newsletter:\n\n', 'See /clearly/this path:\n\n',
    'Resume prompt:\n\n```\nDOOM_Ants, batch 9\n```\n\n', 'Resume prompt:\n```\nx\n```\nMore text\n',
    'Run:\n```\nuse the resume prompt\n```\nThen\n', '- Resume prompt:\n\n      ```\n      x\n      ```\n\n  ',
  ]) expect([before, offered(before)]).toEqual([before, false])
  expect(offered('In a fresh session, run:\n\n', 'bash')).toBe(false)
  const drawing = 'Resume prompt:\n\n```typst\n#rect()\n```'
  expect(markResumeBlocks(drawing)).toBe(drawing)
})

test('a deeply indented fence inside a resume block does not close it', () => {
  const md = 'Resume prompt:\n\n```resume\nRun:\n    ```bash\n    make\n    ```\nThen /clear\n```\n'
  expect(markResumeBlocks(md)).toBe(md)
  const listed = '- ```sh\n  ls\n  ```\n\nResume prompt:\n\n```\nx\n```\n'
  expect(markResumeBlocks(listed)).toContain('```resume\nx')
})

test('only the language of a resume prompt changes, and Claude is asked for it', () => {
  expect(markResumeBlocks('Resume prompt:\n\n~~~~text title\n```sh\nls\n```\n~~~~\n\n```sh\nls\n```\n'))
    .toBe('Resume prompt:\n\n~~~~resume title\n```sh\nls\n```\n~~~~\n\n```sh\nls\n```\n')
  expect(RESUME_PROMPT).toContain('```resume')
})
