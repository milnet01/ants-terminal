// ANTS-7225 — INV-3, INV-4 and INV-5: what counts as a secret, and that hiding
// and putting back are opposites. Contract: docs/specs/ANTS-7225-secret-masking-mod.md § 3.
// Every key here is made up.
import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { test } from 'node:test'
import { createVault, envEntries, envValueCounts, labelsIn } from '../../../packaging/claude-mod/hooks/secrets.js'

const HEADER = new URL('../../../src/secretredact.h', import.meta.url)
// Mixed letters and digits, n long, the same each time.
const mixed = n => Array.from({ length: n }, (_, i) => 'aZ3kQ9xW7bN2mR5tY8cV1'[(i * 5 + (i >> 3)) % 21]).join('')
const caps = n => mixed(n).toUpperCase()
const PEM = '-----BEGIN OPENSSH PRIVATE KEY-----\n' + mixed(70) + '\n' + mixed(64) + '\n-----END OPENSSH PRIVATE KEY-----'  // gitleaks:allow

// kind -> [text, the part that must go]
const SAMPLES = {
  private_key: [PEM, PEM],
  github_fine_grained_pat: ['x github_pat_' + mixed(82), 'github_pat_' + mixed(82)],
  github_pat: ['x ghp_' + mixed(36), 'ghp_' + mixed(36)],
  github_oauth: ['x gho_' + mixed(36), 'gho_' + mixed(36)],
  github_app: ['x ghs_' + mixed(36), 'ghs_' + mixed(36)],
  gitlab_pat: ['x glpat-' + mixed(20), 'glpat-' + mixed(20)],
  aws_access_key: ['id AKIA' + caps(16) + ' ok', 'AKIA' + caps(16)],
  anthropic: ['x sk-ant-' + mixed(95), 'sk-ant-' + mixed(95)],
  openai_project: ['x sk-proj-' + mixed(80), 'sk-proj-' + mixed(80)],
  openai_service_account: ['x sk-svcacct-' + mixed(80), 'sk-svcacct-' + mixed(80)],
  openai_admin: ['x sk-admin-' + mixed(80), 'sk-admin-' + mixed(80)],
  openai: ['x sk-' + mixed(48) + ' ok', 'sk-' + mixed(48)],
  slack: ['x xoxb-1234567890-' + mixed(12), 'xoxb-1234567890-' + mixed(12)],
  slack_app: ['x xapp-1-' + mixed(16), 'xapp-1-' + mixed(16)],
  google_api_key: ['x AIza' + mixed(35) + ' ok', 'AIza' + mixed(35)],
  google_oauth: ['x ya29.' + mixed(24), 'ya29.' + mixed(24)],
  stripe: ['x sk_live_' + mixed(24) + ' ok', 'sk_live_' + mixed(24)],
  jwt: ['x eyJ' + mixed(20) + '.eyJ' + mixed(24) + '.' + mixed(30), 'eyJ' + mixed(20) + '.eyJ' + mixed(24) + '.' + mixed(30)],
  bearer: ['Authorization: Bearer ' + mixed(12) + '.' + mixed(20), mixed(12) + '.' + mixed(20)],
  basic_auth: ['Authorization: Basic dXNlcjpwYXNzd29yZDE=', 'dXNlcjpwYXNzd29yZDE='],
  url_credentials: ['git clone https://ann:hunter2-hunter2@git.example/x.git', 'hunter2-hunter2'],
  generic_secret: ['"client_secret": "' + mixed(24) + '"', mixed(24)],
}

test('INV-3: every kind SecretRedact knows is found, and only the key goes', () => {
  const kinds = [...readFileSync(HEADER, 'utf8').matchAll(/^\s*QStringLiteral\("([a-z_]+)"\), [01] \},$/gm)].map(m => m[1])
  assert.ok(kinds.length > 15, 'the rules in src/secretredact.h were not found')
  assert.deepEqual(Object.keys(SAMPLES).sort(), [...kinds].sort(), 'a kind has no sample here')
  for (const [kind, [text, secret]] of Object.entries(SAMPLES)) {
    const { text: hidden, labels } = createVault().hide(text)
    assert.equal(labels.length, 1, kind + ': ' + hidden)
    assert.equal(hidden, text.replace(secret, '{{ants-secret:' + labels[0] + '}}'), kind)
    if (kind !== 'generic_secret') assert.match(labels[0], new RegExp('^' + kind + '-[0-9a-f]{6}$'))
  }
  // A key cut off before its END, as head prints it, with cat -n's or grep's line numbers too.
  const cut = PEM.slice(0, 90)
  for (const text of [cut, cut.replace('\n', '\n     2\t'), cut.replace('\n', '\n2-')])
    assert.equal(createVault().hide(text).labels.length, 1, text)
})

test('INV-3: ordinary text is not taken for a secret', () => {
  const text = [
    'commit 9f2b7c41d0e8a6535b1c2d3e4f5061728394a5b6',
    'id 123e4567-e89b-12d3-a456-426614174000',
    '"integrity": "sha512-Zx81Kq0PfT7mW3sYb5Nc9RgLh2VjD4aEo6UiQtXyBvCnMz1w8r0kS5dF7gHj3K9lPq2=="',
    'the basic responsibilities of a maintainer; a bearer responsibilities-and-duties-list',
    'postgres://postgres:postgres@localhost/app',
    'https://ann:$PASSWORD_FROM_ENV@host/x and https://ann:<password>@host/x',
    'token = aaaaaaaaaaaaaa11',
    'token = parser.nextToken()',
    'password: string',
    'key: /var/cache2/build10/objects',
    'git author = 9f2b7c41d0e8a6535b1c',
    'const keyData = base64ToUint8Array(input); keyData = base64ToUint8Array.from(x)',
    'auth: src/auth/v2/oauth2_client.py, auth: src/auth/v2/oauth2_client',
    'token = config.auth2.oauth2Token3Value',
    'see the basic src/layouts/Grid2Column file; the token type is bearer',
    'src/auth/v2/handler.ts:40 and bearer src/auth/v2/handler.ts:40',
    '{"api":"http://localhost:3000","contact":"dev@example.com"} http://localhost:3000?mail=dev@example.com',
    'const BEGIN = "-----BEGIN PRIVATE KEY-----"; const n = 1',  // gitleaks:allow
    'function wrap(body) { return BEGIN + body + END }',
    'const END = "-----END PRIVATE KEY-----"',
  ].join('\n')
  assert.deepEqual(createVault().hide(text), { text, labels: [] })
})

test('INV-3: a secret is found however its assignment is written', () => {
  const K = 'Zq8fK2mNv7Xw3PbL9dRt'
  for (const [text, secret = K] of [
    ['12:API_TOKEN=' + K], ['backend/.env:STRIPE_SECRET=' + K], ['Environment=API_KEY=' + K], ['AUTH_ENV=API_KEY=' + K],
    ['docker run --env=API_TOKEN=' + K + ' x'], ['msg="token=' + K + '"'], ['-e "API_KEY=' + K + '"'],
    ['token := "' + K + '"'], ['"api_key" => "' + K + '"'], ['"{\\"token\\": \\"' + K + '\\"}"'],
    ['API_TOKEN=' + K + '.Hs5TailPart9Qz', K + '.Hs5TailPart9Qz'], ['the api_key=' + K + '.'], ['API_KEY=' + K + '==', K + '=='],
    ['?token=' + K + '&page=2'], ['API_TOKEN=12|' + K, '12|' + K],
    ['Authorization: Bearer 12|' + K, '12|' + K],
    ['smtp://me@example.com:AppPassw0rd99@smtp.example.com', 'AppPassw0rd99'],
    ['postgres://user:p@ssw0rd123x@host/db', 'p@ssw0rd123x'],
    ['mongodb://u:hunter2hunter2@h1:27017,h2:27017/db', 'hunter2hunter2'],
  ]) {
    const { text: hidden, labels } = createVault().hide(text)
    assert.equal(labels.length, 1, text + ' -> ' + hidden)
    assert.equal(hidden, text.replace(secret, () => '{{ants-secret:' + labels[0] + '}}'))
  }
})

const awsKey = 'AKIA' + '0123456789ABCDEF'
const otherAwsKey = 'ASIA' + caps(16)
const urlValue = 'https://user:' + 'demo123456AbCD!;tail'
for (const [name, prefix, value, suffix, kind] of [
  ['assignment ends after a shape', 'password=', awsKey + '!rest-of-the-password', '', 'secret'],
  ['assignment starts before a shape', 'password=', 'demo1-' + awsKey, '', 'secret'],
  ['assignment equals a shape', 'password=', awsKey, '', 'aws_access_key'],
  ['assignment overlaps two shapes', 'password=', awsKey + '!' + otherAwsKey, '', 'secret'],
  ['two shapes overlap', 'Bearer ', urlValue, '@host/path', 'secret'],
]) {
  test('INV-3: ' + name, () => {
    const text = prefix + value + suffix
    const vault = createVault()
    const { text: hidden, labels } = vault.hide(text)
    assert.equal(vault.putBack(hidden, () => true), text)
    assert.equal(labels.length, 1, hidden)
    assert.equal(hidden, prefix + '{{ants-secret:' + labels[0] + '}}' + suffix)
    assert.match(labels[0], new RegExp('^' + kind + '-[0-9a-f]{6}$'))
    assert.equal(vault.get(labels[0]).source, kind === 'secret' ? 'place' : 'shape')
  })
}

test('INV-4: ordinary settings in a .env stay readable, secrets do not', () => {
  const file = [
    '# comment', 'NODE_ENV=production', 'PORT=8080', 'SESSION_KEY_TTL=86400000', 'SSL_KEY_FILE=/etc/ssl/a.pem',
    'AUTH_URL=https://a.example/login', 'API_URL=https://api2.example.com/v10', 'CACHE_DIR=/var/cache2/build10/objects',
    'REDIS_KEY_PREFIX=myproject', 'AUTH_PROVIDER=key-cloak', 'SESSION_COOKIE_NAME=MyApp_Session',
    'GIT_AUTHOR_NAME=Jane Example', 'PUBLIC_KEY=pk_live_1234567890', 'EMPTY_KEY=', 'REF_KEY=${OTHER_KEY}',
    "DB_PASSWORD='p#ss w0rd'", 'export API_KEY=abcd1234 # note', 'QUOTED_TOKEN="a\\"b c\\nd e"',
    'DATABASE_URL=postgres://ann:hunter2hunter2@db/app', 'PLAIN_ID=' + mixed(24),
    'WORD_PASSWORD=correct-horse', 'MIXED_KEY=qWeRtYuIoPasDf',
  ].join('\n')
  const pairs = text => envEntries(text).map(({ name, value }) => [name, value])
  const counted = pairs(file).filter(([name, value]) => envValueCounts(name, value))
  assert.deepEqual(counted, [
    ['DB_PASSWORD', 'p#ss w0rd'], ['API_KEY', 'abcd1234'], ['QUOTED_TOKEN', 'a"b c\nd e'],
    ['DATABASE_URL', 'postgres://ann:hunter2hunter2@db/app'], ['PLAIN_ID', mixed(24)],
    ['WORD_PASSWORD', 'correct-horse'], ['MIXED_KEY', 'qWeRtYuIoPasDf'],
  ])
  const pem = pairs('PRIVATE_KEY="' + PEM + '"\nNEXT_KEY=abcd1234')
  assert.deepEqual(pem, [['PRIVATE_KEY', PEM], ['NEXT_KEY', 'abcd1234']])
  assert.deepEqual(pairs(String.fromCodePoint(0xfeff) + 'API_KEY=abcd1234'), [['API_KEY', 'abcd1234']], 'a byte order mark hid the first line')
})

test('INV-5: putting back what was hidden gives the first text, and labels hold', () => {
  const run = turned => {
    const vault = createVault()
    const files = ['API_KEY=abcd1234\nLONG_KEY=abcd1234yy\nJSON_KEY="line1\\nline2 é"\nCOST_KEY="a\\$bcd1234"', 'API_KEY=other-value-99']
    for (const file of turned ? files.reverse() : files) vault.learnEnv(file)
    const text = [
      'a abcd1234 b abcd1234yy c other-value-99', JSON.stringify({ k: 'line1\nline2 é' }),
      '?k=' + encodeURIComponent('line1\nline2 é'), 'Bearer ' + mixed(30), 'https://ann:hunter2-hunter2@h/',
      'client_secret=' + mixed(24), PEM, 'COST_KEY="a\\$bcd1234"',
    ].join('\n')
    const { text: hidden, labels } = vault.hide(text)
    return { vault, text, hidden, labels }
  }
  const { vault, text, hidden, labels } = run()
  for (const value of ['abcd1234', 'other-value-99', 'line1', mixed(24), 'hunter2-hunter2', 'BEGIN OPENSSH'])
    assert.ok(!hidden.includes(value), value + ' is still in ' + hidden)
  for (const label of ['LONG_KEY', 'JSON_KEY-json', 'JSON_KEY-url', 'COST_KEY-file'])
    assert.ok(labelsIn(hidden).includes(label), label + ' is not in ' + hidden)
  assert.equal(vault.putBack(hidden, () => true), text)
  assert.deepEqual(vault.hide(hidden), { text: hidden, labels: [] }, 'hidden text was hidden again')
  const known = vault.size()
  for (const again of ['Bearer {{ants-secret:X}}', 'https://ann:{{ants-secret:bearer-3fa91c}}@h',
    'https://ann:abcd{{ants-secret:NOT_KNOWN}}@h', 'see {{ants-secret:github_pat-3fa91c}}'])
    assert.deepEqual(vault.hide(again), { text: again, labels: [] })
  assert.equal(vault.size(), known, 'a stand-in was learned as a secret')
  assert.equal(new Set(labels).size, labels.length)
  assert.equal(run().hidden, hidden, 'a second run gave other labels')
  // One name with two values: neither has the plain name, so no order of
  // reading the files can swap them.
  assert.equal(run(true).hidden, hidden, 'the order of the files decides a label')
  assert.equal(vault.get('API_KEY'), undefined)
})

test('§ 11: at most 500 values are kept, those found by shape dropped first', () => {
  const vault = createVault()
  vault.learnEnv('API_KEY=abcd1234')
  vault.hide('client_secret=' + mixed(24))
  for (let i = 0; i < 600; ++i) vault.hide('glpat-' + mixed(20) + i)
  assert.equal(vault.size(), 501)   // a .env value is not counted
  assert.equal(vault.hide('abcd1234 ' + mixed(24)).labels.length, 2)
  assert.equal(vault.get(labelsIn(vault.hide('glpat-' + mixed(20) + 599).text)[0]).value, 'glpat-' + mixed(20) + 599)
  // Values found beside a name push out one another, never a .env value; and
  // none is dropped while the text that holds it is being hidden.
  const many = Array.from({ length: 600 }, (_, i) => 'api_token=' + mixed(20) + String(i).padStart(4, '0')).join('\n')
  assert.equal(vault.hide(many).labels.length, 600)
  assert.equal(vault.size(), 501)
  assert.equal(vault.hide('abcd1234').labels.length, 1)
  // A value first found by its shape, then read from a .env file.
  const later = createVault()
  later.hide('glpat-' + mixed(20))
  later.learnEnv('ANY=glpat-' + mixed(20))
  assert.equal(later.get(labelsIn(later.hide('glpat-' + mixed(20)).text)[0]).source, 'env')
})

test('§ 11: a megabyte of awkward text takes linear time', () => {
  for (const text of [('eyJeyJeyJ-'.repeat(20) + '-----BEGIN X PRIVATE KEY-----' + '://a:' + ' key key key=').repeat(4000),  // gitleaks:allow
    'key='.repeat(250_000), 'key:' + '.'.repeat(1e6) + 'x', '://a:b@'.repeat(140_000), '-----BEGIN PRIVATE KEY-----' + '1:2-3\t'.repeat(150_000)]) {
    const from = performance.now()
    createVault().hide(text)
    const ms = performance.now() - from
    assert.ok(ms < 3000, ms + ' ms for ' + text.slice(0, 30))
  }
})
