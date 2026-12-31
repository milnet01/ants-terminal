// Ants's settings for this add-on, from its config.json. They follow the file
// while the session runs. Listed in docs/standards/mcp-config-keys.md.

export const settings = { maskSecrets: true, warnRepeats: true }

let checkedAt = 0, stamp = ''

export async function configHome($) {
  return (await $.env.get('XDG_CONFIG_HOME')) || (await $.env.get('HOME')) + '/.config'
}

export async function readSettings($) {
  if (Math.abs(Date.now() - checkedAt) < 1000) return   // the clock can be set back
  const path = await configHome($) + '/ants-terminal/config.json'
  const found = await $.fs.stat(path).catch(() => undefined)
  const now = found ? found.mtimeMs + ':' + found.size : 'none'
  if (now !== stamp) {
    try {
      const { 'claude.mask_secrets': mask, 'claude.warn_repeats': warn } = found ? JSON.parse(await $.fs.read(path)) : {}
      settings.maskSecrets = mask !== false
      settings.warnRepeats = warn !== false
      stamp = now
    } catch {}   // caught half-written: the last answer stands, and the file is read again
  }
  checkedAt = Date.now()
}
