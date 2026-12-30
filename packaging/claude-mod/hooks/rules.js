// ANTS-7225 — what the secret finder looks for: data only, no logic.
// Contract: docs/specs/ANTS-7225-secret-masking-mod.md § 2.3 and § 2.5.

// § 2.3 A — a name holding one of these names a secret...
export const SECRET_WORD = /KEY|TOKEN|SECRET|PASS|PWD|CREDENTIAL|AUTH|PRIVATE|SALT|DSN|WEBHOOK|COOKIE/i
// ...unless it is meant to be public, or names a person (GIT_AUTHOR_NAME).
export const NOT_SECRET_WORD = /PUBLIC|(?:^|[^A-Za-z])AUTHOR(?:[^A-Za-z]|$)/i

// ...and one of these names a secret whatever the value; under the others a
// value made of plain words is a setting (REDIS_KEY_PREFIX=myproject).
export const SECRET_BY_NAME = /PASS|PWD|SECRET/i

// Values too ordinary to hide, in lower case. Shorter than 8 characters never
// counts, so none is listed.
export const ORDINARY = new Set([
  'accept-new', 'anonymous', 'changeme', 'change-me', 'change_me', 'database', 'debugging', 'default_value',
  'defaults', 'developer', 'development', 'disabled', 'example.com', 'internal', 'localhost',
  'metadata', 'minioadmin', 'password', 'postgres', 'postgresql', 'production', 'rabbitmq', 'redacted', 'required',
  'security', 'superuser', 'test1234', 'testtest', 'undefined', 'username', 'your-api-key', 'your-key-here', 'your_api_key', 'your_key_here', 'your-secret', 'your_secret',
  'your-token', 'your_token', '<password>', '<your-key>', '[redacted]',
])

// § 2.3 B — the kinds SecretRedact::detail::rules() lists in
// src/secretredact.h, but generic_secret. test_secrets.mjs reads that list and
// fails when a kind is missing here. A capture group, where there is one, is
// the secret; the rest of the match is kept. "context" marks a shape known only
// by what stands beside it: its value must also look like a secret, by the
// rule named.
// private_key is found by hand in secrets.js: its block runs over many lines.
export const KEY_BEGIN = /-----BEGIN [^\-\n]*PRIVATE KEY(?: BLOCK)?-----/g
export const KEY_END = /-----END [^\-\n]*PRIVATE KEY(?: BLOCK)?-----/g
// What a key holds between its two markers. Without it they are two strings in
// a program, and what lies between is code.
export const KEY_BODY = /[A-Za-z0-9+/=]{32}/
// What follows a BEGIN with no END (head -20 id_rsa): header and base64 lines,
// their line breaks real or written \n, line numbers in front allowed (cat -n,
// grep -n).
export const KEY_CUT = /(?:\s|\\[nr]|\d{1,6}(?:[\t|]|[:-](?! ))|[A-Za-z0-9-]+: [^\n]*\n)*(?:[A-Za-z0-9+/=]{16,}(?:\s|\\[nr]|\d{1,6}(?:[\t|]|[:-](?! )))*)+/y
export const SHAPES = [
  { kind: 'github_fine_grained_pat', re: /\bgithub_pat_[A-Za-z0-9_]{82,}/dg },
  { kind: 'github_pat', re: /\bghp_[A-Za-z0-9]{36,}/dg },
  { kind: 'github_oauth', re: /\bgho_[A-Za-z0-9]{36,}/dg },
  { kind: 'github_app', re: /\bgh[sur]_[A-Za-z0-9]{36,}/dg },
  { kind: 'gitlab_pat', re: /\bglpat-[A-Za-z0-9_\-]{20,}/dg },
  { kind: 'aws_access_key', re: /\b(?:AKIA|ASIA)[0-9A-Z]{16}\b/dg },
  { kind: 'anthropic', re: /\bsk-ant-[A-Za-z0-9_\-]{90,}/dg },
  { kind: 'openai_project', re: /\bsk-proj-[A-Za-z0-9_\-]{80,}/dg },
  { kind: 'openai_service_account', re: /\bsk-svcacct-[A-Za-z0-9_\-]{80,}/dg },
  { kind: 'openai_admin', re: /\bsk-admin-[A-Za-z0-9_\-]{80,}/dg },
  { kind: 'openai', re: /\bsk-[A-Za-z0-9]{48}\b/dg },
  { kind: 'slack', re: /\bxox[abpros]-[A-Za-z0-9-]{10,}/dg },
  { kind: 'slack_app', re: /\bxapp-[A-Za-z0-9-]{10,}/dg },
  { kind: 'google_api_key', re: /\bAIza[A-Za-z0-9_\-]{35}(?![A-Za-z0-9_\-])/dg },
  { kind: 'google_oauth', re: /\bya29\.[A-Za-z0-9_\-]{20,}/dg },
  { kind: 'stripe', re: /\b(?:sk|rk)_live_[A-Za-z0-9]{24,}\b/dg },
  // The lookbehind tries each run of these characters once, so a long run
  // costs linear time.
  { kind: 'jwt', re: /(?<![A-Za-z0-9_\-])eyJ[A-Za-z0-9_\-]{10,}\.eyJ[A-Za-z0-9_\-]{10,}\.[A-Za-z0-9_\-]{10,}/dg },
  { kind: 'bearer', re: /\b[Bb]earer[ \t]+([^\s"'`\\,;<>(){}\[\]]{20,})/dg, context: 'header' },
  { kind: 'basic_auth', re: /\b[Bb]asic[ \t]+([A-Za-z0-9+/]{16,}={0,2})/dg, context: 'header' },
  // To the last @ before a slash: a user name, or a password not written as a
  // URL should have it, can hold one.
  { kind: 'url_credentials', re: /:\/\/[^\s/:"'`<>]*:([^\s/"'`<>]+)@/dg, context: 'url' },
]

// § 2.3 C — name = value, "name": "value", name := value, "name" => value, and
// each with its quotes written \". Group 1 is the name. It ends where the
// value starts, so in 12:API_KEY=x or --env=API_KEY=x the next name is found.
export const ASSIGNED = /(?<![A-Za-z0-9_\-])([A-Za-z0-9_.\-]{2,80})\\?["']?[ \t]{0,8}(?::=|=>|[:=])[ \t]{0,8}\\?["']?/g
// The value: up to a space, a quote or a bracket. 12|x is one kind of token.
export const ASSIGNED_VALUE = /(?:\d+\|)?[^\s"'`\\,;&|<>(){}\[\]]{16,}/y

// § 2.5 — the tools whose command runs in a shell, and the characters each
// shell reads as plain text inside and outside quotes.
export const SHELL_SAFE = {
  Bash: /^[A-Za-z0-9_./:@%+=,\-]*$/,
  Monitor: /^[A-Za-z0-9_./:@%+=,\-]*$/,
  PowerShell: /^[A-Za-z0-9_./:%+=\-]*$/,
}
// § 2.5 — a command that publishes its text: the value never goes in. It names
// the program and, anywhere after it, one of the words. Taking too many costs
// Claude a second command; missing one publishes a secret.
export const PUBLISHES = [
  { program: /(?<![\w.-])git(?![\w.-])/, word: /(?<=[\s"'`(])(?:commit|tag|notes)(?=$|[\s"'`;&|)])/ },
  { program: /(?<![\w.-])gh(?![\w.-])/, word: /(?<=[\s"'`(])(?:issue|pr|release|gist|api)(?=$|[\s"'`;&|)])/ },
]
// § 2.4 — bytes, not text: never searched.
export const BINARY_TYPE = /^(?:image|audio|video|font)\/|^application\/(?:pdf|zip|gzip|octet-stream)\b/
// § 2.5 — the tools that write a file: the field naming it, and the fields
// holding its text.
export const FILE_TOOLS = {
  Edit: { path: 'file_path', text: ['old_string', 'new_string'] },
  Write: { path: 'file_path', text: ['content'] },
  NotebookEdit: { path: 'notebook_path', text: ['new_source'] },
}
