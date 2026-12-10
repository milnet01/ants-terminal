// Ants Terminal (ANTS-7912): the "Resume in new session" button of a code
// block. A click hands the block to Ants' client, which opens a new Ants tab
// in this session's folder and starts Claude with the block as its first
// message. Shown only in Ants with its client found (env.ts: resumeBin).
import type { Target } from './targets'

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
