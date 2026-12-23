// Ants Terminal (ANTS-7912): the "Resume in new session" button of a code
// block. A click hands the block to Ants' client, which opens a new Ants tab
// in this session's folder and starts Claude with the block as its first
// message. Shown only in Ants with its client found (env.ts: resumeBin), and
// only on a resume prompt's block (ANTS-7985): the template puts the button on
// a block whose language is `resume`, and markResumeBlocks gives it to one.
import { isTypstInfo } from './markdown'
import type { Target } from './targets'

export const RESUME_LANGUAGE = 'resume'
// What Claude is told in Ants (a system prompt section, beside TYPST_PROMPT).
export const RESUME_PROMPT =
  'When you give a resume prompt, the text a fresh session starts from, put the whole of it in one fenced code block whose language is `resume`, as in ```resume. ' +
  'Ants Terminal shows a "Resume in new session" button on that block. Use `resume` for no other block.'

// A fence line as an opening fence: what is before it (list and quote markers
// too), its mark, its language and the rest. Backticks after a backtick mark
// make it code in the line, not a fence.
const OPENING = /^((?:[ \t]*(?:>|[-+*](?=[ \t])|\d{1,9}[.)](?=[ \t])))*[ \t]*)(`{3,}(?=[^`]*$)|~{3,})[ \t]*([^\s`]*)(.*)$/
// A blank line, also inside a quote.
const BLANK = /^[\s>]*$/
// Blocks of prose, which a resume prompt is, rather than of code.
const PROSE = new Set(['', 'text', 'txt', 'plaintext', 'markdown', 'md'])
const FRESH = /\b(fresh|new|next)\W+(claude\W+)?(code\W+)?(session|chat|conversation)\b|(^|\s)\/clear\b|\bstart(ing)?\W+fresh\b/i

// Whether a code block is a resume prompt: its language is `resume`, or the
// paragraph just before it (one line, '' for none) names a resume prompt, or,
// on a block of prose, a fresh session or /clear. Hearth's rule (HRTH-0294).
export function isResumePrompt(language: string, paragraph: string): boolean {
  const lower = language.toLowerCase()
  if (lower === RESUME_LANGUAGE) return true
  if (/\bresume\W+prompt\b/i.test(paragraph)) return true
  return PROSE.has(lower) && FRESH.test(paragraph)
}

// The answer with `resume` as the language of each resume prompt's block. A
// live typst block keeps its own, or it would show as code.
export function markResumeBlocks(md: string): string {
  let open: string | null = null
  let indent = 0 // where the open block's fence starts
  let paragraph: string[] = []
  let ended = false // a blank line came after `paragraph`
  return md.split('\n').map(line => {
    if (open) {
      const prefix = /^[ \t>]*/.exec(line)![0]
      const bare = line.slice(prefix.length).trimEnd()
      // A fence indented 4 or more past the opening one is the block's text.
      if (prefix.length <= indent + 3 && bare.startsWith(open) && bare === open[0]!.repeat(bare.length)) open = null
      return line
    }
    const m = OPENING.exec(line)
    if (m) {
      const [, before, mark, language, rest] = m as unknown as [string, string, string, string, string]
      const isOne = !isTypstInfo(language) && isResumePrompt(language, paragraph.join(' '))
      open = mark
      indent = before.length
      paragraph = []
      return isOne ? `${before}${mark}${RESUME_LANGUAGE}${rest}` : line
    }
    if (BLANK.test(line)) ended = true
    else {
      if (ended) paragraph = []
      ended = false
      paragraph.push(line)
    }
    return line
  }).join('\n')
}

export type ResumeTarget = Extract<Target, { kind: 'resume' }>
type Ran = { exitCode: number; stdout?: string }
type Run = (argv: readonly string[], init: { stdin: string; timeoutMs: number }) => Promise<Ran>

// The client reads the block from a file: one made private (umask 077) in
// the cache folder, deleted when the script exits or is stopped (HUP, INT,
// TERM), so a timeout leaves none. A failed write sends nothing. $1 the
// cache folder, $2 the client, $3 the folder the new tab starts in; the
// block on stdin. The script's exit code is the client's.
export const RESUME_SH =
  'umask 077; f=$(mktemp "$1/resume.XXXXXX") || exit 4; ' +
  'trap \'rm -f "$f"\' EXIT; trap \'exit 129\' HUP INT TERM; ' +
  'cat > "$f" || exit 4; "$2" --claude-session "$f" --remote-cwd "$3"'
// The client waits up to 10 s for Ants' reply (RemoteControl::runClient).
export const RESUME_TIMEOUT_MS = 15000

export const resumeArgv = (cache: string, bin: string, cwd: string) => ['sh', '-c', RESUME_SH, 'sh', cache, bin, cwd]

// The toast for a client run: 0 the tab opened, 2 Ants refused (its reply
// JSON on stdout), 3 nothing listens (the Ants switch is off).
export function resumeText(ran: Ran | null): string {
  if (ran?.exitCode === 0) return 'Opened a new Claude tab'
  if (ran?.exitCode === 3) return 'Ants is not taking requests: turn on "Draw Claude\'s answers as pages" in Ants Settings'
  if (ran?.exitCode === 2) {
    try {
      const reply = JSON.parse((ran.stdout ?? '').trim().split('\n').pop() ?? '') as { error?: unknown }
      if (typeof reply.error === 'string' && reply.error) return `Ants refused: ${reply.error}`
    } catch {}
    return 'Ants refused the request'
  }
  return 'could not start a new Claude tab'
}

// The block texts (with their language) whose client run is still in
// flight: a second click on one, or on another block with the same text,
// sends nothing (Hearth disables its button the same way).
const inFlight = new Set<string>()
const keyOf = (t: ResumeTarget) => JSON.stringify([t.lang ?? '', t.text])

// One click: run the client once for this block, unless a run for it is
// still in flight. Resolves the toast text.
export async function resumeBlock(run: Run, o: { target: ResumeTarget; cache: string; bin: string; cwd: string }): Promise<string> {
  const key = keyOf(o.target)
  if (inFlight.has(key)) return 'Already starting'
  inFlight.add(key)
  try {
    const ran = await run(resumeArgv(o.cache, o.bin, o.cwd), { stdin: o.target.text, timeoutMs: RESUME_TIMEOUT_MS }).catch(() => null)
    return resumeText(ran)
  } finally {
    inFlight.delete(key)
  }
}
