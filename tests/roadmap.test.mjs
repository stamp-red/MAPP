import { test } from 'node:test'
import assert from 'node:assert/strict'
import { spawnSync } from 'node:child_process'
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { join } from 'node:path'
import { fileURLToPath } from 'node:url'
import { catalog, eligible, prerequisites } from '../.github/work.mjs'

// A closed middle task must never hide an unfinished ancestor from either gate.
const rows = [
  ['001', 'docs', '-', 'Source'],
  ['002', 'docs', '001', 'Build'],
  ['003', 'docs', '002', 'Candidate'],
  ['090', 'decision', '003', 'Release']
]
const tsv = ['id\tstage\tarea\tkind\trequires\ttitle\tacceptance',
  ...rows.map(([id, kind, deps, title]) =>
    [id, 'M0', 'docs', kind, deps, title, 'Review ' + title].join('\t'))].join('\n')
const url = n => 'https://github.com/stamp-red/MAPP/issues/' + n
function roadmap(numbers = [41, 42, 43, 44]) {
  return ['**Exit demonstration** · Check the candidate.',
    ...rows.map(([id, , , title]) => '- [ ] [MAP-' + id + '] ' + title),
    ...rows.flatMap(([id], i) => numbers[i] ? ['[MAP-' + id + ']: ' + url(numbers[i])] : [])
  ].join('\n')
}

const tasks = catalog(tsv, roadmap())
const done = {state: 'closed', state_reason: 'completed'}
function fixture() {
  const states = [[], [], ['state:ready'], ['state:blocked']]
  const issues = tasks.map(({key, number, kind}, i) => ({
    id: 1000 + number, number, html_url: url(number), user: {login: 'github-actions[bot]'},
    body: '<!-- roadmap:' + key + ' -->', state: 'open', assignees: [],
    labels: ['roadmap', 'kind:' + kind, 'priority:P0', 'area:docs',
      ...states[i]].map(name => ({name})),
    ...(i < 2 ? done : {})
  }))
  const attached = issues.map(i => i.id)
  issues.push({id: 1070, number: 70, html_url: url(70), user: {login: 'github-actions[bot]'},
    body: '<!-- roadmap-parent:M0 -->'})
  return {issues, attached}
}

// Run the real entry point with only synthetic files, environment and REST data.
function run(data, operation, markdown = roadmap(), expectedError, catalogText = tsv) {
  const cwd = mkdtempSync(join(tmpdir(), 'mapp-roadmap-'))
  try {
    mkdirSync(join(cwd, '.github'))
    writeFileSync(join(cwd, '.github', 'roadmap.tsv'), catalogText)
    writeFileSync(join(cwd, 'ROADMAP.md'), markdown)
    const runner = fileURLToPath(new URL('./fixtures/roadmap-runner.mjs', import.meta.url))
    const result = spawnSync(process.execPath, [runner], {
      cwd, input: JSON.stringify(data), encoding: 'utf8', timeout: 20_000, windowsHide: true,
      env: {
        SystemRoot: process.env.SystemRoot, OPERATION: operation, GH_TOKEN: 'fixture-only',
        GITHUB_ACTIONS: 'true', GITHUB_EVENT_NAME: 'workflow_dispatch',
        GITHUB_REF: 'refs/heads/main', GITHUB_REPOSITORY: 'stamp-red/MAPP', GITHUB_SHA: 'fixture'
      }
    })
    assert.equal(result.status, 0, result.error?.message || result.stderr)
    const state = JSON.parse(result.stdout)
    if (expectedError) assert.match(state.error, expectedError)
    else assert.equal(state.error, null)
    return state
  } finally {
    rmSync(cwd, {recursive: true, force: true})
  }
}

function checkState(data, number, state) {
  const issue = data.issues.find(i => i.number === number)
  assert.deepEqual(issue.labels.map(l => l.name).filter(s => s.startsWith('state:')), ['state:' + state])
}

for (const reason of ['reopened', 'not_planned', 'missing']) {
  test(reason + ' ancestor blocks a candidate and the final decision', () => {
    const data = fixture()
    const [root, , candidate, release] = data.issues
    if (reason === 'missing') data.issues.shift()
    else if (reason === 'reopened') Object.assign(root, {state: 'open', state_reason: 'reopened'})
    else root.state_reason = reason

    assert(!eligible(tasks, data.issues).includes(tasks[2]))
    const doc = reason === 'missing' ? roadmap([null, 42, 43, 44]) : roadmap()
    checkState(run(data, 'refresh', doc), 43, 'blocked')

    // Even a completed candidate cannot unlock a release with a broken ancestor.
    Object.assign(candidate, done, {labels: []})
    release.labels.at(-1).name = 'state:maintainer'
    assert(!prerequisites(tasks[3], tasks, data.issues))
    checkState(run(data, 'refresh', doc), 44, 'blocked')
    if (reason === 'missing') data.issues.unshift(root)
    Object.assign(root, done)
    assert(prerequisites(tasks[3], tasks, data.issues))
    release.labels.at(-1).name = 'state:blocked'
    checkState(run(data, 'refresh'), 44, 'maintainer')
  })
}

test('duplicate or missing published markers stop publication before any write', () => {
  const data = fixture()
  Object.assign(data.issues[2], done, {labels: []})
  data.issues.push({...data.issues[0], id: 1099, number: 99, html_url: url(99)})
  const duplicate = run(data, 'publish', roadmap(), /Duplicate task MAP-001/)
  assert.deepEqual(duplicate.writes, [])
  checkState(duplicate, 44, 'blocked')
  data.issues.pop()
  const original = data.issues[0].body
  data.issues[0].body = 'Edited'
  const missing = run(data, 'publish', roadmap(), /Check published issue marker and link for MAP-001/)
  assert.deepEqual(missing.writes, [])
  checkState(missing, 44, 'blocked')
  data.issues[0].body = original
  checkState(run(data, 'publish'), 44, 'maintainer')
})

test('partial publication recovers one child, preserves edits and reruns without writes', () => {
  const data = fixture()
  data.issues.splice(2, 1)
  data.attached.splice(2, 1)
  data.issues[2].body += '\n\nLocal note\n\n**Prerequisites** · None'
  const partial = roadmap([41, 42, null, 44])
  const first = run(data, 'publish', partial)
  assert.deepEqual(first.writes, ['POST issues', 'POST issues/70/sub_issues', 'PATCH issues/44'])
  const child = first.issues.find(i => i.body.includes('<!-- roadmap:MAP-003 -->'))
  assert.deepEqual(first.attached, [...data.attached, child.id])
  assert.notEqual(child.id, child.number)
  assert(first.issues[2].body.includes('Local note\n\n**Prerequisites** · [MAP-003](' + child.html_url + ')'))
  checkState(first, 44, 'blocked')
  assert.deepEqual(eligible(catalog(tsv, partial), first.issues), [])

  // Simulate interruption between creating the issue and attaching it to its parent.
  const resumed = run({...first, attached: data.attached}, 'publish', partial)
  assert.deepEqual(resumed.writes, ['POST issues/70/sub_issues'])
  assert.deepEqual(resumed.attached, first.attached)
  checkState(resumed, 44, 'blocked')

  const rerun = run(first, 'publish', partial)
  assert.deepEqual(rerun.writes, [])
  assert.deepEqual(rerun.issues, first.issues)
  assert.deepEqual(rerun.attached, first.attached)
  const linked = roadmap([41, 42, child.number, 44])
  assert.deepEqual(eligible(catalog(tsv, linked), first.issues).map(t => t.key), ['MAP-003'])
  Object.assign(child, done, {labels: []})
  const restored = run(first, 'refresh', linked)
  checkState(restored, 44, 'maintainer')
  assert.deepEqual(eligible(catalog(tsv, linked), restored.issues), [])
})

const s1Rows = [
  ['205', 'feature', '001', 'Service host'],
  ['206', 'feature', '205', 'Local administration'],
  ['214', 'decision', '206', 'Service deployment decision']
]
const s1Tsv = tsv + '\n' + s1Rows.map(([id, kind, deps, title]) =>
  [id, 'S1', 'service', kind, deps, title, 'Prove ' + title].join('\t')).join('\n')
const serviceRoadmap = roadmap() + '\n' + [
  '## Self-hosted Linux service',
  ...s1Rows.map(([id, , , title]) => '- [ ] [MAP-' + id + '] ' + title),
  '**Service exit demonstration** · Verify an installed service, then record a maintainer deployment decision.'
].join('\n')
const linkedServiceRoadmap = numbers => serviceRoadmap + '\n' +
  s1Rows.map(([id], index) => '[MAP-' + id + ']: ' + url(numbers[index])).join('\n')
const serviceIssue = (state, key) => state.issues.find(issue =>
  issue.body?.includes('<!-- roadmap:MAP-' + key + ' -->'))

test('S1 has its own parent and deployment gate, and unpublished tasks cannot be claimed', () => {
  const data = fixture()
  assert.deepEqual(eligible(catalog(s1Tsv, serviceRoadmap), data.issues)
    .filter(task => task.stage === 'S1'), [])

  const first = run(data, 'publish', serviceRoadmap, undefined, s1Tsv)
  const parent = first.issues.find(issue => issue.body?.includes('<!-- roadmap-parent:S1 -->'))
  assert(parent)
  assert.equal(parent.milestone.title, 'S1 · Installed Linux service')
  assert(parent.body.includes('**Service exit demonstration**'))
  assert(parent.body.includes('#self-hosted-linux-service'))
  const serviceIssues = s1Rows.map(([id]) => serviceIssue(first, id))
  assert(serviceIssues.every(Boolean))
  assert.deepEqual(first.attachedByParent[parent.number], serviceIssues.map(issue => issue.id))
  assert.notEqual(serviceIssues[0].id, serviceIssues[0].number)
  checkState(first, serviceIssues[0].number, 'ready')
  checkState(first, serviceIssues[1].number, 'blocked')
  checkState(first, serviceIssues[2].number, 'blocked')
  checkState(first, 44, 'blocked') // Desktop release is independent of S1.

  const linked = linkedServiceRoadmap(serviceIssues.map(issue => issue.number))
  assert.deepEqual(eligible(catalog(s1Tsv, linked), first.issues)
    .filter(task => task.stage === 'S1').map(task => task.key), ['MAP-205'])
  const rerun = run(first, 'publish', linked, undefined, s1Tsv)
  assert.deepEqual(rerun.writes, [])
  assert.deepEqual(rerun.attachedByParent[parent.number], first.attachedByParent[parent.number])

  Object.assign(serviceIssues[0], done, {labels: []})
  Object.assign(serviceIssues[1], done, {labels: []})
  const refreshed = run(first, 'refresh', linked, undefined, s1Tsv)
  checkState(refreshed, serviceIssues[2].number, 'maintainer')
  checkState(refreshed, 44, 'blocked')
  assert(!eligible(catalog(s1Tsv, linked), refreshed.issues)
    .some(task => task.key === 'MAP-214'))
})

test('S1 release ancestry and exit text are validated before publication writes', () => {
  const data = fixture()
  const missingExit = serviceRoadmap.replace(/^\*\*Service exit demonstration\*\*.*$/m, '')
  assert.deepEqual(run(data, 'publish', missingExit,
    /S1 requires one service exit demonstration/, s1Tsv).writes, [])

  const missingPrerequisite = s1Tsv.replace(
    '214\tS1\tservice\tdecision\t206\t',
    '214\tS1\tservice\tdecision\t205\t')
  assert.deepEqual(run(data, 'publish', serviceRoadmap,
    /Check S1 service gate prerequisites for MAP-206/, missingPrerequisite).writes, [])

  const mixedRelease = s1Tsv.replace(
    '090\tM0\tdocs\tdecision\t003\t',
    '090\tM0\tdocs\tdecision\t003,205\t')
  assert.deepEqual(run(data, 'publish', serviceRoadmap,
    /S1 must remain outside the 1.0 release gate/, mixedRelease).writes, [])
})
