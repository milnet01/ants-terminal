// ANTS-7225 — finds secret values in text, swaps each for a stand-in, and
// swaps back. Knows nothing of Claude Code; masking.js wires it to the session.
// Contract: docs/specs/ANTS-7225-secret-masking-mod.md § 2.2 and § 2.3.

import {
  ASSIGNED, ASSIGNED_VALUE, KEY_BEGIN, KEY_BODY, KEY_CUT, KEY_END, NOT_SECRET_WORD, ORDINARY, SECRET_BY_NAME, SECRET_WORD, SHAPES,
} from './rules.js'

const STAND_IN = /\{\{ants-secret:([A-Za-z0-9_-]{1,140})\}\}/g
const MIN_LENGTH = 8
const MOST_VALUES = 500

export const standIn = label => '{{ants-secret:' + label + '}}'
export const labelsIn = text => [...text.matchAll(STAND_IN)].map(m => m[1])

const namesSecret = name => SECRET_WORD.test(name) && !NOT_SECRET_WORD.test(name)

// Six hex digits of a hash (FNV-1a): only so a value gets the same label again
// after a resume.
function shortHash(value) {
  let h = 0x811c9dc5
  for (let i = 0; i < value.length; ++i) h = Math.imul(h ^ value.charCodeAt(i), 0x01000193) >>> 0
  return h.toString(16).padStart(8, '0').slice(2)
}

function entropyPerCharacter(value) {
  const seen = new Map()
  for (const c of value) seen.set(c, (seen.get(c) ?? 0) + 1)
  let bits = 0
  for (const n of seen.values()) bits -= (n / value.length) * Math.log2(n / value.length)
  return bits
}

const looksRandom = value =>
  value.length >= 16 && /^[A-Za-z0-9+/_-]+={0,2}$/.test(value) && /[A-Za-z]/.test(value) && /\d[^\d]*\d/.test(value) &&
  entropyPerCharacter(value) >= 3.5

// An ordinary word, a run of one character, or a reference to a value kept
// elsewhere.
const isOrdinary = value =>
  value.length < MIN_LENGTH || ORDINARY.has(value.toLowerCase()) || /^(.)\1*$/s.test(value) || /^\$\{[^}]*\}$/.test(value)

// A file path. A base64 key can start with a slash too, so a path has no part
// that looks random, and holds a second slash or a file's ending.
function isPath(value) {
  if (/^[A-Za-z]:\\/.test(value)) return true
  if (!/^[\w./~@+ -]+$/.test(value) || value.split('/').some(looksRandom)) return false
  return /^(?:~|\.\.?)?\/[^/]+\//.test(value) ||
    /\/[^/]*\.(?:asc|cer|cfg|conf|crt|db|env|gpg|ini|json|key|log|p12|pem|pfx|pub|py|sh|sqlite|ts|js|txt|ya?ml)$/i.test(value)
}

// src/auth/v2/oauth2_client.py:40 — a path from no root. Each part reads as
// words, so a base64 key with a slash in it is not one.
function isRelativePath(value) {
  const parts = value.replace(/(?::\d+){1,2}$/, '').split('/')
  return parts.length > 1 && parts.every(part =>
    !looksRandom(part) && /^(?:[a-z]|[A-Z][a-z]{2}|\d{1,3}(?!\d)|[_.\-@~])*$/.test(part))
}

// Plain words: myproject, key-cloak, MyApp_Session.
const isWords = value => /^(?:[A-Z]?[a-z]+|[A-Z]+)(?:[-_. ]?[A-Z][a-z]+|[-_. ][a-z]+|[-_. ][A-Z]+)*$/.test(value) &&
  value.split(/[-_. ]|(?=[A-Z][a-z])/).every(word => word.length !== 1 && word.length <= 20)

// Every key shape in the text (§ 2.3 B): { kind, start, end, byPlace }.
function shapesIn(text) {
  const found = []
  if (text.includes('PRIVATE KEY')) {
    // One pass over the END markers, however many BEGINs the text holds.
    const ends = [...text.matchAll(KEY_END)].map(m => m.index + m[0].length)
    let from = 0, e = 0
    for (const m of text.matchAll(KEY_BEGIN)) {
      if (m.index < from) continue
      const body = m.index + m[0].length
      while (e < ends.length && ends[e] <= body) ++e
      KEY_CUT.lastIndex = body
      const whole = e < ends.length && KEY_BODY.test(text.slice(body, ends[e]))
      const end = whole ? ends[e] : KEY_CUT.test(text) ? KEY_CUT.lastIndex : 0
      if (!end) continue
      found.push({ kind: 'private_key', start: m.index, end, byPlace: false })
      from = end
    }
  }
  for (const { kind, re, context } of SHAPES) {
    for (const m of text.matchAll(re)) {
      const [start, end] = m.indices[1] ?? m.indices[0]
      const value = text.slice(start, end)
      if (context && (isOrdinary(value) || /^[$<{]|^%\w+%$/.test(value))) continue
      if (context === 'header' && (!/[\d=]/.test(value) || isRelativePath(value))) continue
      // http://localhost:3000?mail=dev@example.com
      if (context === 'url' && /^\d{1,5}[?#,]/.test(value)) continue
      found.push({ kind, start, end, byPlace: Boolean(context) })
    }
  }
  return found
}

// The value assigned at this place in the text (§ 2.3 C), or undefined. The text
// up to the first dot or other mark must look random: config.auth2.token does not.
function assignedValue(text, start, end) {
  while (end > start && text[end - 1] === '.') --end   // a sentence's
  const value = text.slice(start, end)
  if (!looksRandom(/^(?:\d+\|)?([A-Za-z0-9+/_-]*={0,2})/.exec(value)[1]) || isPath(value) || isRelativePath(value)) return
  if (text[end] === '(' && /^[A-Za-z_][\w.]*$/.test(value)) return   // a function's name
  return value
}

const isUrl = value => /^[a-z][a-z0-9+.-]*:\/\//i.test(value)

// Whether a .env line's value is a secret (§ 2.3 A).
export function envValueCounts(name, value) {
  if (isOrdinary(value)) return false
  const shapes = shapesIn(value)
  if (shapes.some(s => (s.start === 0 && s.end === value.length) || s.kind === 'url_credentials')) return true
  if (isPath(value)) return false
  if (looksRandom(value) && !/PUBLIC/i.test(name)) return true
  if (isWords(value) && !SECRET_BY_NAME.test(name)) return false
  return namesSecret(name) && !/^\d+$/.test(value) && (!isUrl(value) || /WEBHOOK/i.test(name))
}

// A .env file's lines: { name, value, written, quote }. Quotes round a value,
// and a comment after an unquoted one, are not part of it. Only a key block runs
// over lines. written is the value as the file spells it.
export function envEntries(text) {
  const line = /^[ \t]*(?:export[ \t]+)?([A-Za-z_][\w.-]*)[ \t]*=[ \t]*(?:"((?:[^"\\\r\n]|\\.)*)"|'([^'\r\n]*)'|(["']-----BEGIN [^"']*["'])|([^\r\n]*))/gm
  const unescape = s => s.replace(/\\([nrt"\\$])/g, (_, c) => ({ n: '\n', r: '\r', t: '\t' })[c] ?? c)
  return [...text.replace(/^\u{FEFF}/u, '').matchAll(line)].map(([, name, double, single, block, bare]) => {
    const written = double ?? single ?? block?.slice(1, -1) ?? bare.replace(/(?:^|[ \t]+)#.*$/, '').trim()
    return { name, written, value: double === undefined ? written : unescape(double),
      quote: double !== undefined ? '"' : single !== undefined ? "'" : block ? 'block' : '' }
  })
}

// The values known so far. One value has one label, and one label one value.
export function createVault() {
  // label -> { value, label, base, source }, and from a .env file { name, file,
  // quote }; in the order found. base is the label of the value it is a form of.
  const byLabel = new Map()
  const labelOf = new Map()   // value -> label
  const shown = new Set()     // base labels Claude has been given
  const shared = new Set()    // names with two values, so with no plain label

  const asLabel = wanted => wanted.replace(/[^A-Za-z0-9_-]/g, '_').slice(0, 120)

  function freeLabel(wanted) {
    const name = asLabel(wanted)
    let label = name
    for (let n = 2; byLabel.has(label); ++n) label = name + '-' + n
    return label
  }

  const familyOf = base => [...byLabel.values()].filter(v => v.base === base)

  // A .env value's label: its name, unless two values have that name. Then each
  // has its hash too, so that no order of reading the files swaps the two. One
  // Claude was already given keeps its label.
  function envLabel(name, value) {
    const plain = asLabel(name)
    const first = byLabel.get(plain)
    if (!first && !shared.has(plain)) return plain
    if (first && !shown.has(plain)) {
      shared.add(plain)
      const base = freeLabel(plain + '-' + shortHash(first.value))
      for (const v of familyOf(plain)) {
        byLabel.delete(v.label)
        v.label = base + v.label.slice(plain.length)
        v.base = base
        byLabel.set(v.label, v)
        labelOf.set(v.value, v.label)
      }
    }
    return plain + '-' + shortHash(value)
  }

  // Forgets the oldest values past the limit, those found by shape first: they
  // are found again when seen. A .env value is never forgotten, as its file is
  // not read again.
  function trim() {
    const found = [...byLabel.values()].filter(v => v.base === v.label && v.source !== 'env')
    if (found.length <= MOST_VALUES) return
    found.sort((a, b) => (a.source === 'place') - (b.source === 'place'))
    const forget = new Set(found.slice(0, found.length - MOST_VALUES).map(v => v.label))
    for (const v of [...byLabel.values()]) {
      if (!forget.has(v.base)) continue
      byLabel.delete(v.label)
      labelOf.delete(v.value)
    }
  }

  function put(value, wanted, known, base) {
    const label = freeLabel(wanted)
    byLabel.set(label, { value, label, base: base ?? label, ...known })
    labelOf.set(value, label)
    return label
  }

  // known: { source: 'env', 'shape' or 'place' }, and a .env line's fields.
  function learn(value, wanted, known, written = value) {
    if (labelOf.has(value)) {
      if (known.source === 'env') for (const v of familyOf(byLabel.get(labelOf.get(value)).base)) Object.assign(v, known)
      return
    }
    const label = put(value, known.source === 'env' ? envLabel(known.name, value) : wanted, known)
    // The value as JSON, a URL and its file write it: each a value of its own,
    // so putting it back gives what was there.
    const forms = [['json', JSON.stringify(value).slice(1, -1)], ['url', encodeURIComponent(value.toWellFormed?.() ?? value)], ['file', written]]
    for (const [form, text] of forms)
      if (!labelOf.has(text)) put(text, label + '-' + form, known, label)
  }

  // Learns every shape in the text, and what is assigned to a secret's name
  // (§ 2.3 C). A match that touches a stand-in is one hidden before.
  function learnFrom(text) {
    const hidden = [...text.matchAll(STAND_IN)].map(m => [m.index, m.index + m[0].length])
    const touches = (ranges, start, end) => ranges.some(([a, b]) => start < b && end > a)
    const learnPlace = value => learn(value, 'secret-' + shortHash(value), { source: 'place' })
    const shapes = shapesIn(text).filter(({ start, end }) => !touches(hidden, start, end))
    for (const s of shapes) {
      const value = text.slice(s.start, s.end)
      learn(value, s.kind + '-' + shortHash(value), { source: s.byPlace ? 'place' : 'shape' })
    }

    shapes.sort((a, b) => a.start - b.start || b.end - a.end)
    const taken = []
    for (let i = 0; i < shapes.length;) {
      const first = shapes[i++]
      let end = first.end
      while (i < shapes.length && shapes[i].start < end) end = Math.max(end, shapes[i++].end)
      taken.push({ start: first.start, end })
      if (end > first.end) learnPlace(text.slice(first.start, end))
    }

    let firstTaken = 0
    let runEnd = 0   // a=b=c is one run, read once
    for (const m of text.matchAll(ASSIGNED)) {
      if (!namesSecret(m[1])) continue
      const start = m.index + m[0].length
      if (start >= runEnd) {
        ASSIGNED_VALUE.lastIndex = start
        runEnd = ASSIGNED_VALUE.test(text) ? ASSIGNED_VALUE.lastIndex : start
      }
      const value = assignedValue(text, start, runEnd)
      if (value === undefined) continue
      let end = start + value.length
      if (touches(hidden, start, end)) continue
      while (firstTaken < taken.length && taken[firstTaken].end <= start) ++firstTaken
      const first = taken[firstTaken]
      if (first && first.start <= start && end <= first.end) continue

      let unionStart = start
      for (let i = firstTaken; i < taken.length && taken[i].start < end; ++i) {
        unionStart = Math.min(unionStart, taken[i].start)
        end = Math.max(end, taken[i].end)
      }
      learnPlace(text.slice(unionStart, end))
    }
  }

  // The text with every known value swapped for its stand-in, and the labels
  // used, a form's under the value's own.
  function swap(text) {
    const present = [...labelOf.keys()].filter(v => text.includes(v)).sort((a, b) => b.length - a.length)
    if (!present.length) return { text, labels: [] }
    const escaped = present.map(v => v.replace(/[.*+?^${}()|[\]\\/-]/g, '\\$&'))
    const labels = new Set()
    const out = text.replace(new RegExp([STAND_IN.source, ...escaped].join('|'), 'g'), match => {
      const label = labelOf.get(match)
      if (label === undefined) return match   // a stand-in
      labels.add(byLabel.get(label).base)
      return standIn(label)
    })
    for (const label of labels) shown.add(label)
    return { text: out, labels: [...labels] }
  }

  return {
    learnEnv(text, file) {
      const entries = envEntries(text)
      for (const { name, value, written, quote } of entries) {
        if (!envValueCounts(name, value)) continue
        // Only a plain line, the one with its name, can be read back by a
        // short command (masking.js, howToLoad).
        const once = written === value && quote !== 'block' && entries.filter(entry => entry.name === name).length === 1
        learn(value, name, { source: 'env', name, file, quote: once ? quote : undefined }, written)
        // The password inside a URL counts on its own too.
        learnFrom(value)
      }
    },
    // The three steps of hiding, for a caller with many texts that belong
    // together: learn from all, swap all, then trim.
    learnFrom, swap, trim,
    hide(text) {
      learnFrom(text)
      const out = swap(text)
      trim()
      return out
    },
    // The text with a stand-in swapped back where allow(entry) says so.
    putBack(text, allow) {
      return text.replace(STAND_IN, (whole, label) => {
        const v = byLabel.get(label)
        return v && allow(v) ? v.value : whole
      })
    },
    get: label => byLabel.get(label),
    size: () => [...byLabel.values()].filter(v => v.base === v.label).length,
  }
}
