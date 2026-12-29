import { test } from 'node:test'
import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { catalog, eligible, owns, verifyPR, verifyChecks, checkPaths, prerequisites } from './work.mjs'

const read = file => readFileSync(new URL(file, import.meta.url), 'utf8')
const tasks = catalog(read('roadmap.tsv'), read('../ROADMAP.md'))
const get = id => tasks.find(t => t.key === id)
const issue = (t, fields = {}) => ({
  user: {login: 'github-actions[bot]'}, number: t.number,
  labels: ['roadmap', 'state:ready', 'kind:' + t.kind, 'priority:' + t.priority].map(name => ({name})),
  assignees: [], state: 'open', body: '<!-- roadmap:' + t.key + ' -->', ...fields
})

test('links use published issue numbers, not task suffixes', () => {
  assert.equal(get('MAP-023').number, 33)
  assert(get('MAP-002').scope.some(s => s.includes('comparison specification')))
  assert.equal(new Set(tasks.map(t => t.number)).size, tasks.length)
})

test('unpublished tasks and tasks depending on them are unavailable', () => {
  const markdown = read('../ROADMAP.md').replace(/^\[MAP-002\]: .+$/m, '')
  const pending = catalog(read('roadmap.tsv'), markdown)
  assert(!pending.some(t => t.key === 'MAP-002'))
  const pre = issue(get('MAP-002'), {state: 'closed', state_reason: 'completed'})
  assert.deepEqual(eligible(pending, [pre, issue(get('MAP-003'))]), [])
})

test('an indirect prerequisite must stay complete even with a stale ready label', () => {
  const root = get('MAP-002')
  const middle = get('MAP-003')
  const leaf = {...get('MAP-005'), deps: [middle.key]}
  const chain = [root, middle, leaf]
  const done = {state: 'closed', state_reason: 'completed'}
  const closed = issue(middle, done)
  assert.deepEqual(eligible(chain, [issue(root, done), closed, issue(leaf)]), [leaf])
  for (const fields of [{state: 'open'}, {...done, state_reason: 'not_planned'}]) {
    const ancestor = issue(root, fields)
    assert(!prerequisites(leaf, chain, [ancestor, closed]))
    assert(!eligible(chain, [ancestor, closed, issue(leaf)]).includes(leaf))
  }
  assert(!prerequisites(leaf, chain, [closed]))
  const cycle = [{...root, deps: [middle.key]}, middle, leaf]
  assert(!prerequisites(leaf, cycle, [issue(root, done), closed]))
})

test('an empty queue is a successful stop, eligible tasks sort by priority, stage and key', () => {
  assert.deepEqual(eligible(tasks, []), [])
  assert.deepEqual(eligible(tasks, ['MAP-029', 'MAP-002', 'MAP-023'].map(id => issue(get(id))))
    .map(t => t.key), ['MAP-002', 'MAP-023', 'MAP-029'])
})

test('a stale ready label cannot bypass incomplete, missing or canceled prerequisites', () => {
  const task = get('MAP-003')
  const pre = get('MAP-002')
  for (const reason of ['not_planned', 'duplicate', null]) {
    assert.deepEqual(eligible(tasks, [issue(task), issue(pre, {state: 'closed', state_reason: reason})]), [])
  }
  assert.deepEqual(eligible(tasks, [issue(task)]), [])
  assert.deepEqual(eligible(tasks, [issue(task), issue(pre, {state: 'closed', state_reason: 'completed'})]), [task])
})

test('a prerequisite reopened during implementation blocks the merge', () => {
  const previous = issue(get('MAP-002'), {state: 'closed', state_reason: 'completed'})
  assert(prerequisites(get('MAP-003'), tasks, [previous]))
  previous.state = 'open'
  assert(!prerequisites(get('MAP-003'), tasks, [previous]))
})

test('never claim decisions, future work, assigned issues, stale claims, PRs or lookalikes', () => {
  const t = get('MAP-002')
  for (const change of [{assignees: [{login: 'alex'}]}, {user: {login: 'other'}},
    {body: issue(t).body + '\n**Claim** · alex / other'}, {pull_request: {}}, {body: 'fake'},
    {labels: [...issue(t).labels, {name: 'kind:tracking'}]}, {state: 'closed'}]) {
    assert.deepEqual(eligible(tasks, [issue(t, change)]), [])
  }
  for (const kind of [{kind: 'decision'}, {stage: 'Future'}]) {
    const changed = {...t, ...kind}
    assert.deepEqual(eligible([changed], [issue(changed)]), [])
  }
})

test('agents sharing a login cannot take one another’s PRs', () => {
  const t = get('MAP-002')
  const i = issue(t, {assignees: [{login: 'alex'}], body: issue(t).body + '\r\n**Claim** · alex / one'})
  i.labels[1].name = 'state:claimed'
  assert(owns(i, t, 'alex', 'one', 'claimed'))
  assert(!owns(i, t, 'alex', 'two', 'claimed'))
  assert(!owns(i, t, 'other', 'one', 'claimed'))
  assert(!owns(i, t, 'alex', 'one', 'review'))
})

test('merge binds the PR, actor, base, issue and reviewed head', () => {
  const context = {actor: 'alex', branch: 'work/example', number: 33, sha: 'abc', base: 'def'}
  const pr = {state: 'OPEN', author: {login: 'alex'}, baseRefName: 'main', headRefName: 'work/example',
    baseRefOid: 'def', headRefOid: 'abc', body: 'Closes #33\n', mergeStateStatus: 'CLEAN',
    closingIssuesReferences: [{url: 'https://github.com/stamp-red/MAPP/issues/33'}]}
  verifyPR(pr, context)
  assert.throws(() => verifyPR({...pr, closingIssuesReferences: [...pr.closingIssuesReferences, {url: 'other'}]}, context))
  for (const change of [{state: 'CLOSED'}, {isDraft: true}, {isCrossRepository: true},
    {headRefOid: 'new'}, {baseRefOid: 'new'}, {author: {login: 'someone'}}, {baseRefName: 'next'},
    {headRefName: 'other'}, {body: 'Closes #330'}, {reviewDecision: 'CHANGES_REQUESTED'},
    {reviewDecision: 'REVIEW_REQUIRED'}, {mergeStateStatus: 'BLOCKED'}]) {
    assert.throws(() => verifyPR({...pr, ...change}, context))
  }
})

test('CI must include a passing MAPP checks PR run and no failed or pending checks', () => {
  const ok = {name: 'MAPP checks', workflow: 'MAPP checks', event: 'pull_request', bucket: 'pass'}
  verifyChecks([ok])
  assert.throws(() => verifyChecks([]))
  assert.throws(() => verifyChecks([{...ok, event: 'push'}]))
  for (const bucket of ['pending', 'fail', 'cancel']) assert.throws(() => verifyChecks([ok, {bucket}]))
})

test('ordinary product and issue template edits are eligible, changes to automation require a maintainer', () => {
  checkPaths(['src/main.cpp', 'ROADMAP.md', '.github/ISSUE_TEMPLATE/example.yml'])
  for (const path of ['AGENTS.md', 'LICENSE', '.github/workflows/checks.yml', '.github/work.mjs',
    '.github/roadmap.tsv', '.github/CODEOWNERS']) assert.throws(() => checkPaths([path]))
})
