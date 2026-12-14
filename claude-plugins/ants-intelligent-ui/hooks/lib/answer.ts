// One Markdown text through the answer pipeline: its key, the compiled
// pages, and the states before they are ready (while it streams, its last
// live picture; blank while it compiles, then the engine's text). The AssistantMessage hook, the plan
// (its ExitPlanMode rows) and the Markdown files Claude sends all draw
// through it.
import type { EngineInterface } from 'claude-code'

import { BLANK_AFTER_LIVE_MS, BLANK_RESUMED_MS, DEFAULT_THEME, LIVE_REDRAW_MS, LIVE_STILL_MS, LIVE_SWEEP_MS, RESULTS_KEPT, SETTLE_MS } from './settings'
import { epochOpen, fauxBoldOf, finalized, keep, lastKey, lastText, live, liveKeys, liveRuns, liveShown, pending, queue, refresh, results, running, S, type Env, type Frame, type Job, type Result, type Room } from './state'
import { fontFit, hashOf, inlineOf, renderKey, sizing } from './draw'
import { needsRoom } from './markdown'
import { pictureColumns } from './frame'
import { isFlipHere } from './terminal'
import { pictureRowsFor } from './images'
import { designInMemory, designKey, loadDesign } from './designs'
import { resultOf, touchLater } from './typst'
import { enqueue, finalize, forget, waitBlank } from './stream'
import { extendEpoch } from './epoch'
import { delay, cat, exec } from './api'

// `pages`: draw these (with `bytes` over ssh); `blank`: draw an empty box;
// `text`: draw the engine's own row.
export type Drawing = { kind: 'pages'; result: Result; bytes?: string[] } | { kind: 'blank' } | { kind: 'text' }

export type PagesInput = {
  // Keys the text's place (its message, its row).
  id: string
  text: string
  // The terminal now (frameFor): the picture's columns, its cell, the rows
  // a drawing has room for.
  frame: Frame
  env: Env
  // The text may still grow (an answer); a plan is final when it is drawn,
  // so it never waits as live.
  canStream: boolean
  // The folder relative images start from (a Markdown file's); else the session's.
  base?: string
  // Its row is on screen (e.props.onScreen): true compiles first; false is
  // known off screen (its job does not hold an epoch's commit); undefined:
  // not known.
  onScreen?: boolean | undefined
}

const pt = (v: number) => Math.round(v * 100) / 100

// The keys whose folder was touched in this load (bounded). Not the same as
// touchLater's set: that one empties at each flush, this one stops a redraw
// from noting the key again after it.
const TOUCHED_KEPT = 4096
const touched = new Set<string>()

// Per id: its text's hash and whether it needs a room, so a redraw of the
// same text (a scroll) does not hash or scan it again. Bounded as `results`.
const texts = new Map<string, { text: string; textHash: string; hasRoom: boolean }>()
function textOf(id: string, text: string) {
  const was = texts.get(id)
  if (was && was.text === text) return was
  const now = { text, textHash: hashOf([text]), hasRoom: needsRoom(text) }
  keep(texts, id, now, RESULTS_KEPT)
  return now
}

// The room for a text's drawings, when it needs one: the room height now,
// and its design (kept on disk; when missing, the space now, factor 1). A
// text that is still live reads no file (it changes at each piece): the
// design in memory, else the space now, recorded only once a final compile
// of that text succeeds.
async function roomOf($: EngineInterface, o: { hasRoom: boolean; textHash: string; base?: string; env: Env; rows: number; widthPt: number; rowPt: number; isLive: boolean }): Promise<Room | undefined> {
  if (!o.hasRoom) return undefined
  const heightPt = pt(pictureRowsFor(o.rows, S.height) * o.rowPt)
  const key = designKey(o.textHash, o.base)
  const kept = o.isLive ? (designInMemory(key) ?? null) : await loadDesign($, o.env.designs, key).catch(() => null)
  const design = kept ?? { widthPt: pt(o.widthPt), heightPt }
  return { heightPt, design, designKey: key, isNew: !kept }
}

// A key compiled in an earlier load (S.onDisk): its pages.json read at once,
// with no queue and no blank. Null when it can not be read.
async function fromDisk($: EngineInterface, env: Env, key: string): Promise<Result | null> {
  if (!S.onDisk.has(key)) return null
  const dir = `${env.cache}/${key}`
  const text = await cat($, `${dir}/pages.json`).catch(() => null)
  const got = text ? resultOf(text) : null
  if (!got) {
    S.onDisk.delete(key)
    return null
  }
  touchLater($, dir)
  keep(results, key, got, RESULTS_KEPT)
  return got
}

export async function pagesOf($: EngineInterface, o: PagesInput): Promise<Drawing> {
  const { id, text, env, base, frame } = o
  // A row drawn in an open epoch: its rows still come (extendEpoch).
  if (epochOpen()) extendEpoch($)
  const { cell, rows } = frame
  const columns = pictureColumns(frame, env.inline)
  const { textHash, hasRoom } = textOf(id, text)
  const active = S.look ?? { name: DEFAULT_THEME, dir: `${env.root}/render/themes/${DEFAULT_THEME}`, stamp: '0' }
  const { columnPt } = fontFit(env.metrics, S.size)
  const { widthPt, rowPt } = sizing(columns, cell, columnPt)
  // Live (see below), as known before the design is read.
  const liveNow = () => {
    const seen = lastText.get(id)
    return o.canStream && (live.has(id) || (seen !== text && !finalized.has(id) && (S.stepsLive > 0 || seen !== undefined)))
  }
  const room = await roomOf($, { hasRoom, textHash, base, env, rows, widthPt, rowPt, isLive: liveNow() })
  const flip = isFlipHere(env)
  const key = renderKey({
    textHash, columns, cell, size: S.size, mode: S.theme, termFont: env.termFont,
    columnPt, templateStamp: env.stamp, look: active, inline: env.inline, herdr: env.herdr, flip, base, room, grid: S.grid, fauxBold: fauxBoldOf(env.metrics),
    resume: !!env.resumeBin,
  })
  const seen = lastText.get(id)
  const changed = seen !== text
  keep(lastText, id, text, RESULTS_KEPT)
  const job: Job = {
    key, requestId: id, text, columns, cell, theme: S.theme, size: S.size, grid: S.grid, themeDir: active.dir, env, epoch: S.epoch,
    ...(base ? { base } : {}), ...(room ? { room } : {}), ...(flip ? { flip } : {}), ...(o.onScreen !== undefined ? { onScreen: o.onScreen } : {}),
  }
  // The picture drawn last for the same text, at another key.
  const was = lastKey.get(id)
  const old = was && was.textHash === textHash && was.key !== key ? results.get(was.key) : undefined
  // An epoch is open: the row keeps its old picture (at its own box) until
  // the commit, so all rows swap in one redraw. The target compiles now
  // (or is read from disk); a result for it, even 'failed', waits.
  if (epochOpen() && old && old !== 'failed') {
    if (!results.has(key) && !(await fromDisk($, env, key))) {
      // Ants: a block still streaming stays live, and compiles as a live picture.
      if (live.has(id)) {
        addLiveKey(id, key)
        enqueue($, { ...job, isLive: true })
      } else {
        forget(id)
        enqueue($, job)
      }
    }
    const drawing = await withBytes($, env, old)
    if (drawing.kind === 'pages') return drawing
  }
  const inMemory = results.get(key)
  const got = inMemory ?? (await fromDisk($, env, key))
  if (got === 'failed') {
    // Ants: a live compile that failed (a drawing half written) leaves the
    // block live, on its last live picture.
    if (isLiveKey(id, key)) return (await liveDrawing($, env, id)) ?? { kind: 'blank' }
    forget(id)
    return { kind: 'text' }
  }
  if (got) {
    // A key in use: its folder is touched once per load (the 2-day cleanup
    // goes by use); fromDisk and compile touch the folders they read.
    if (inMemory && !touched.has(key)) {
      if (touched.size >= TOUCHED_KEPT) touched.clear()
      touched.add(key)
      touchLater($, `${env.cache}/${key}`)
    }
    // Ants: a live picture of the text now leaves the block live, so it is
    // still made final (and its design kept) when the request moves on.
    if (!isLiveKey(id, key)) forget(id)
    if (o.canStream) noteShown($, env, id, key, got)
    // Its Job as it draws, for the probe of a copy: no text (the probe reads
    // doc.json), and its env as now (a font read later changes the env).
    keep(lastKey, id, { key, textHash, job: { ...job, text: '', env: { ...env } } }, RESULTS_KEPT)
    return withBytes($, env, got)
  }
  // Live: its text streams (inside a request we saw, or changing since we
  // last drew it). Drawn as its last live picture, else blank; final at the
  // request's next block or end, or once still for LIVE_STILL_MS (SETTLE_MS
  // when no request was seen).
  const isLive = o.canStream && (live.has(id) || (changed && !finalized.has(id) && (S.stepsLive > 0 || seen !== undefined)))
  if (isLive) {
    const was = live.get(id)
    if (!was || changed) {
      was?.still.cancel()
      const still = delay($, S.stepsLive > 0 ? LIVE_STILL_MS : SETTLE_MS, () => finalize($, id, false))
      live.set(id, { job, still })
    } else live.set(id, { job, still: was.still })
    pending.get(id)?.timer.cancel()
    pending.delete(id)
    redrawLive($, id, job)
    return (await liveDrawing($, env, id)) ?? { kind: 'blank' }
  }
  // Final and not drawn yet: compile at once. Same text at another size:
  // the old picture (at its own box) until the new one is ready; else blank
  // for a moment, then the text.
  enqueue($, job)
  if (old && old !== 'failed') {
    const drawing = await withBytes($, env, old)
    if (drawing.kind === 'pages') return drawing
  }
  // A block that streamed: its last live picture, until the final one is ready.
  const shown = liveKeys.has(id) ? await liveDrawing($, env, id) : null
  if (shown) return shown
  waitBlank($, id, textHash, finalized.has(id) ? BLANK_AFTER_LIVE_MS : BLANK_RESUMED_MS)
  return pending.get(id)?.showText ? { kind: 'text' } : { kind: 'blank' }
}

// The pages to draw: over ssh with their bytes (the text when a page can not go).
async function withBytes($: EngineInterface, env: Env, result: Result): Promise<Drawing> {
  if (!env.inline) return { kind: 'pages', result }
  const bytes = await inlineOf($, result)
  return bytes ? { kind: 'pages', result, bytes } : { kind: 'text' }
}

// Ants: live drawing. Compiles a streaming block's text so far: one compile
// per block at a time, and none within LIVE_REDRAW_MS of the last one's
// start. A change in that time is drawn when the wait or the compile ends.
function redrawLive($: EngineInterface, id: string, job: Job) {
  if (results.has(job.key)) return
  const run = liveRuns.get(id) ?? { busy: false, cool: false, dirty: false }
  keep(liveRuns, id, run, RESULTS_KEPT)
  if (run.busy || run.cool) {
    run.dirty = true
    return
  }
  run.cool = true
  run.dirty = false
  delay($, LIVE_REDRAW_MS, () => {
    run.cool = false
    if (run.dirty && !run.busy) {
      run.dirty = false
      refresh($)
    }
  })
  addLiveKey(id, job.key)
  // Not queued (another block of the same text compiles that key): its end
  // redraws this block too.
  run.busy = enqueue($, { ...job, isLive: true })
}

// `key` is a live picture of block `id`: deleted once a newer one shows.
function addLiveKey(id: string, key: string) {
  const keys = liveKeys.get(id) ?? new Set<string>()
  keys.add(key)
  keep(liveKeys, id, keys, RESULTS_KEPT)
}

const isLiveKey = (id: string, key: string) => live.has(id) && !!liveKeys.get(id)?.has(key)

// The live picture a block shows now, if it has one that can be drawn.
async function liveDrawing($: EngineInterface, env: Env, id: string): Promise<Drawing | null> {
  const shown = liveShown.get(id)
  if (!shown) return null
  const drawing = await withBytes($, env, shown.result)
  return drawing.kind === 'pages' ? drawing : null
}

// A block that can stream draws `key`: it stays on screen while the block's
// next live picture compiles, and the block's older live pictures are deleted
// after LIVE_SWEEP_MS.
function noteShown($: EngineInterface, env: Env, id: string, key: string, result: Result) {
  keep(liveShown, id, { key, result }, RESULTS_KEPT)
  const keys = liveKeys.get(id)
  if (!keys || !env.cache) return
  const gone = [...keys].filter(k => k !== key)
  if (!gone.length) return
  for (const k of gone) keys.delete(k)
  delay($, LIVE_SWEEP_MS, () => {
    const inUse = new Set([...liveShown.values(), ...lastKey.values()].map(s => s.key))
    for (const k of gone) {
      // Still compiling or shown again: it waits for the next sweep.
      if (running.has(k) || queue.some(j => j.key === k) || inUse.has(k)) {
        addLiveKey(id, k)
        continue
      }
      results.delete(k)
      void Promise.resolve(exec($, ['rm', '-rf', `${env.cache}/${k}`], { timeoutMs: 10000 })).catch(() => undefined)
    }
  })
}
