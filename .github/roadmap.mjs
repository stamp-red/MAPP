// Run "node .github/roadmap.mjs check" offline. Writes are restricted to the main workflow.
import { readFileSync } from 'node:fs'
import { setTimeout as sleep } from 'node:timers/promises'
import assert from 'node:assert/strict'

const repo = 'stamp-red/MAPP'
const base = 'https://github.com/' + repo
const env = process.env
const op = process.argv[2] || env.OPERATION || 'check'
const stages = {
  M0: 'Foundation', M1: '0.1 · Comparison CLI', M2: '0.2 · History',
  M3: '0.3 · Desktop', M4: '0.4 · Evidence', M5: '0.5 · Reports',
  M6: '0.6 · CI', M7: '0.9 · Beta', M8: '1.0 · Stable',
  S1: 'Installed Linux service', Future: 'After 1.0'
}
const status = {
  ready: ['238636', 'Available to claim after checking prerequisites'],
  blocked: ['B3261E', 'Waiting for one or more prerequisites'],
  claimed: ['0969DA', 'An agent owns this task'],
  review: ['8250DF', 'Implementation is awaiting independent review'],
  maintainer: ['B7791F', 'Needs a human decision or approval'],
  later: ['6E7781', 'Proposal awaiting promotion into a release']
}

const tasks = new Map()
const lines = path => readFileSync(path, 'utf8').trimEnd().split(/\r?\n/)
for (const row of lines('.github/roadmap.tsv').slice(1)) {
  const [id, stage, area, kind, requires, title, acceptance, extra] = row.split('\t')
  const key = 'MAP-' + id
  assert(/^\d{3}$/.test(id) && stages[stage] && area && kind && title && acceptance && !extra, row)
  assert(!tasks.has(key), 'Duplicate ' + key)
  const deps = requires === '-' ? [] : requires.split(',').map(d => 'MAP-' + d)
  const priority = stage === 'Future' ? 'P3' : stage === 'M2' ? 'P1' : ['M0','M1'].includes(stage) ? 'P0' : 'P2'
  tasks.set(key, {key, stage, area, kind, deps, title, acceptance, priority, scope: []})
}

const published = new Map()
const numbers = new Set()
let boxes = 0
for (const [i, line] of lines('ROADMAP.md').entries()) {
  const link = line.match(/^\[(MAP-\d{3})\]: (\S+)$/)
  if (link) {
    const [, key, url] = link
    const number = Number(url.split('/').pop())
    assert(tasks.has(key) && !published.has(key), 'Unknown or duplicate link ' + key)
    assert(number > 0 && Number.isSafeInteger(number) && !numbers.has(number), 'Bad issue number ' + key)
    assert.equal(url, base + '/issues/' + number)
    published.set(key, number)
    numbers.add(number)
    continue
  }
  const box = /^- \[[ xX]\] /.test(line)
  const match = line.match(/^(?:- \[[ xX]\] |\| )?\[(MAP-\d{3})\] (.*)$/)
  if (box) {
    boxes++
    assert(match, 'Missing task key at line ' + (i + 1))
  }
  if (!match) continue
  const task = tasks.get(match[1])
  assert(task, 'Unknown task ' + match[1])
  // Backlog rows give a short cross-reference to an existing task.
  if (/^\| P\d \|/.test(match[2])) continue
  const text = match[2].replace(/ \|$/, '').replaceAll(' | ', ' · ')
    .replaceAll('](#', '](' + base + '/blob/main/ROADMAP.md#')
    .replace(/\]\((mapp(?:-still)?\.webp)\)/g, '](' + base + '/blob/main/$1)')
  task.scope.push({text, line: i + 1})
}

const ordered = []
const visiting = new Set()
function visit(t) {
  assert(t?.scope.length, 'Missing scope or dependency for ' + t?.key)
  if (ordered.includes(t)) return
  assert(!visiting.has(t), 'Dependency cycle at ' + t.key)
  visiting.add(t)
  for (const dep of t.deps) {
    assert(tasks.has(dep), 'Unknown prerequisite ' + dep)
    visit(tasks.get(dep))
  }
  t.ancestors = new Set(t.deps.flatMap(dep => [dep, ...tasks.get(dep).ancestors]))
  visiting.delete(t)
  ordered.push(t)
}
for (const task of tasks.values()) visit(task)
const release = tasks.get('MAP-090')
const serviceTasks = ordered.filter(task => task.stage === 'S1')
const serviceGate = tasks.get('MAP-214')
const serviceExits = lines('ROADMAP.md').filter(line =>
  line.startsWith('**Service exit demonstration**'))
if (serviceTasks.length) {
  assert(serviceGate?.stage === 'S1' && serviceGate.kind === 'decision',
    'S1 requires the MAP-214 maintainer decision gate')
  assert.equal(serviceExits.length, 1, 'S1 requires one service exit demonstration')
  assert(!serviceGate.ancestors.has(release.key), 'S1 must not depend on the 1.0 release gate')
  for (const task of serviceTasks) {
    assert(!release.ancestors.has(task.key), 'S1 must remain outside the 1.0 release gate')
    if (task !== serviceGate)
      assert(serviceGate.ancestors.has(task.key), 'Check S1 service gate prerequisites for ' + task.key)
  }
}
for (const task of ordered) {
  if (task === release || task.stage === 'S1') continue
  assert.equal(release.ancestors.has(task.key), task.stage !== 'Future',
    'Check 1.0 release prerequisites for ' + task.key)
}
console.log(ordered.length + ' unique tasks, ' + boxes + ' checkboxes, acyclic prerequisites.')
if (published.size !== tasks.size) {
  console.warn('Add links after publishing:', [...tasks.keys()].filter(k => !published.has(k)))
}

const labels = new Map([['roadmap', ['222222', 'Tracked in the MAPP roadmap']]])
labels.set('kind:tracking', ['344259', 'Milestone parent. Claim a sub-issue instead.'])
for (const [name, def] of Object.entries(status)) labels.set('state:' + name, def)
for (const task of ordered) {
  const {area, kind, priority} = task
  labels.set('area:' + area, ['B6E3FF', 'MAPP work area · ' + area])
  labels.set('kind:' + kind, ['D8C5FF', 'Deliverable · ' + kind])
  labels.set('priority:' + priority, [['B60205','D97706','FFD33D','D0D7DE'][priority[1]], 'Roadmap priority ' + priority])
  task.labels = ['roadmap', 'area:' + area, 'kind:' + kind, 'priority:' + priority]
  task.milestone = task.stage + ' · ' + stages[task.stage]
}

const issues = new Map()
const parents = new Map()
const completed = key => issues.get(key)?.state === 'closed' && issues.get(key)?.state_reason === 'completed'
function availability(t) {
  if (t.stage === 'Future') return 'later'
  if (![...t.ancestors].every(completed)) return 'blocked'
  return t.kind === 'decision' ? 'maintainer' : 'ready'
}

function prerequisiteLine(t) {
  const references = t.deps.map(key => '[' + key + '](' + issues.get(key).html_url + ')')
  return '**Prerequisites** · ' + (references.join(' · ') || 'None')
}

function description(t) {
  const doc = base + '/blob/' + env.GITHUB_SHA + '/ROADMAP.md'
  return [
    '<!-- roadmap:' + t.key + ' -->',
    '## Scope',
    t.scope.map(s => '- ' + s.text + ' [Roadmap](' + doc + '#L' + s.line + ')').join('\n'),
    '## Acceptance test', t.acceptance,
    prerequisiteLine(t),
    '## Delivery',
    t.stage === 'Future' ? 'Deferred until maintainers promote this proposal.' :
      t.kind === 'decision' ? 'Requires a maintainer decision. Record approval and supporting evidence before closing.' :
      'Claim this issue through the [agent workflow](' + base + '/blob/main/ROADMAP.md#working-on-github) before starting.',
    'Work on a dedicated branch. Attach reproducible checks using synthetic data, update the matching roadmap items and link the PR with the GitHub issue number. Obtain independent review before merge.',
  ].join('\n\n')
}

if (op === 'check') process.exit(0)
assert(env.GITHUB_ACTIONS === 'true' && env.GITHUB_REPOSITORY === repo &&
  env.GITHUB_REF === 'refs/heads/main' && env.GH_TOKEN, 'Use the main-branch workflow')
assert(['publish', 'refresh', 'claim', 'review', 'release'].includes(op))
if (op !== 'refresh') assert.equal(env.GITHUB_EVENT_NAME, 'workflow_dispatch')

let nextWrite = 0
async function api(path, method = 'GET', body) {
  if (method !== 'GET') await sleep(Math.max(0, nextWrite - Date.now()))
  const response = await fetch('https://api.github.com/repos/' + repo + '/' + path, {
    method,
    headers: {Authorization: 'Bearer ' + env.GH_TOKEN, Accept: 'application/vnd.github+json',
      'Content-Type': 'application/json', 'X-GitHub-Api-Version': '2022-11-28'},
    body: JSON.stringify(body)
  })
  if (method !== 'GET') nextWrite = Date.now() + 1100
  const data = await response.json()
  // Never retry an ambiguous create. Rerunning publish discovers completed writes first.
  assert(response.ok, method + ' ' + path + ' failed (' + response.status + ') ' + data.message)
  return data
}

async function list(path) {
  const result = []
  for (let page = 1; ; page++) {
    const rows = await api(path + (path.includes('?') ? '&' : '?') + 'per_page=100&page=' + page)
    result.push(...rows)
    if (rows.length < 100) return result
  }
}

const bot = 'github-actions[bot]'
for (const issue of await list('issues?state=all&sort=created&direction=asc')) {
  if (issue.pull_request || issue.user.login !== bot) continue
  const stage = issue.body?.match(/<!-- roadmap-parent:(M\d+|S1|Future) -->/)?.[1]
  if (stage) {
    assert(!parents.has(stage), 'Duplicate parent ' + stage)
    parents.set(stage, issue)
    continue
  }
  const key = issue.body?.match(/<!-- roadmap:(MAP-\d{3}) -->/)?.[1]
  if (!tasks.has(key)) continue
  assert(!issues.has(key), 'Duplicate task ' + key)
  issues.set(key, issue)
}

// Never silently replace a published issue if its marker was edited away.
for (const [key, number] of published) {
  assert.equal(issues.get(key)?.number, number, 'Check published issue marker and link for ' + key)
}

// Attach by GitHub database ID, never by display number. Keep any unrelated parent intact.
async function publishParents(milestones) {
  const roadmap = lines('ROADMAP.md')
  const demonstrations = roadmap.filter(line => line.startsWith('**Exit demonstration**'))
  for (const stage of Object.keys(stages)) {
    const children = [...tasks.values()].filter(t => t.stage === stage)
    if (!children.length) continue
    const milestone = children[0].milestone
    let parent = parents.get(stage)
    if (!parent) {
      const gate = stage === 'Future'
        ? 'Promote a proposal only after maintainers review the conditions in the roadmap.'
        : stage === 'S1'
          ? serviceExits[0]
          : demonstrations[Number(stage.slice(1))]
      assert(gate, 'Missing release gate for ' + stage)
      const section = stage === 'Future' ? 'after-10' :
        stage === 'S1' ? 'self-hosted-linux-service' : 'release-plan'
      const body = [
        '<!-- roadmap-parent:' + stage + ' -->',
        '**Tracking issue** · Claim individual sub-issues. Keep this parent unassigned.',
        gate,
        'Use the native sub-issue progress indicator to follow delivery. Review the evidence for all required tasks before closing this parent.',
        '[Roadmap](' + base + '/blob/main/ROADMAP.md#' + section + ') · [Agent workflow](' + base + '/blob/main/ROADMAP.md#working-on-github)'
      ].join('\n\n')
      parent = await api('issues', 'POST', {
        title: '[Tracking] ' + milestone, body,
        labels: ['roadmap', 'kind:tracking'], milestone: milestones.get(milestone)
      })
      assert.equal(parent.user.login, bot)
      parents.set(stage, parent)
    }
    const endpoint = 'issues/' + parent.number + '/sub_issues'
    const attached = new Set((await list(endpoint)).map(row => row.id))
    for (const child of children) {
      const issue = issues.get(child.key)
      if (!attached.has(issue.id)) {
        await api(endpoint, 'POST', {sub_issue_id: issue.id, replace_parent: false})
      }
    }
    console.log(stage, parent.html_url, children.length, 'tasks')
  }
}

async function publish() {
  const existing = new Set((await list('labels')).map(l => l.name))
  for (const [name, [color, description]] of labels) {
    if (!existing.has(name)) await api('labels', 'POST', {name, color, description})
  }
  const milestones = new Map((await list('milestones?state=all')).map(m => [m.title, m.number]))
  for (const task of ordered) {
    if (issues.has(task.key)) continue
    const title = task.milestone
    if (!milestones.has(title)) milestones.set(title, (await api('milestones', 'POST', {title})).number)
    const issue = await api('issues', 'POST', {
      title: '[' + task.key + '] ' + task.title, body: description(task),
      labels: [...task.labels, 'state:' + availability(task)], milestone: milestones.get(title)
    })
    assert.equal(issue.user.login, bot)
    issues.set(task.key, issue)
    console.log(task.key, issue.html_url)
  }
  await publishParents(milestones)
  // Only maintain the generated prerequisite line. Preserve edits and claim records.
  const section = /^\*\*Prerequisites\*\* · (?:None|\[MAP-\d{3}\]\(https:\/\/github\.com\/stamp-red\/MAPP\/issues\/\d+\)(?: · \[MAP-\d{3}\]\(https:\/\/github\.com\/stamp-red\/MAPP\/issues\/\d+\))*)$/m
  for (const task of ordered) {
    const issue = issues.get(task.key)
    const line = prerequisiteLine(task)
    if (issue.state !== 'open' || issue.body.match(section)?.[0] === line) continue
    const live = await api('issues/' + issue.number)
    if (live.state !== 'open' || live.user.login !== bot || live.assignees.length ||
        !live.body?.includes('<!-- roadmap:' + task.key + ' -->') || live.body.includes('**Claim**') ||
        !section.test(live.body)) continue
    const body = live.body.replace(section, line)
    if (body !== live.body) issues.set(task.key, await api('issues/' + issue.number, 'PATCH', {body}))
  }
}

const stateNames = issue => issue.labels.map(l => l.name).filter(s => s.startsWith('state:'))
async function change(issue, state, fields = {}) {
  const keep = issue.labels.map(l => l.name).filter(s => !s.startsWith('state:'))
  const updated = await api('issues/' + issue.number, 'PATCH', {
    ...fields, labels: state ? [...keep, 'state:' + state] : keep
  })
  console.log(updated.html_url, state || 'closed')
  return updated
}

async function refresh() {
  for (const t of ordered) {
    const issue = issues.get(t.key)
    if (!issue) continue
    const states = stateNames(issue)
    if (issue.state === 'closed') {
      if (states.length) await change(issue, null)
      continue
    }
    if (issue.assignees.length || states.some(s => ['state:claimed','state:review'].includes(s))) continue
    const next = availability(t)
    if (states.join() !== 'state:' + next) await change(issue, next)
  }
}

async function work() {
  const {TASK: key, AGENT: agent, GITHUB_ACTOR: actor} = env
  const task = tasks.get(key)
  assert(task && issues.has(key), 'Use a published MAP key')
  assert(/^[A-Za-z0-9][A-Za-z0-9_-]{1,39}$/.test(agent || ''), 'Use a simple 2–40 character agent ID')
  const issue = await api('issues/' + issues.get(key).number)
  assert.equal(issue.state, 'open')
  const ownership = '\n\n**Claim** · ' + actor + ' / ' + agent
  if (op === 'claim') {
    assert.equal(published.get(key), issue.number, 'Wait for the issue link in ROADMAP.md')
    assert.equal(availability(task), 'ready')
    assert.deepEqual(stateNames(issue), ['state:ready'])
    assert(!issue.assignees.length && !issue.body.includes('**Claim**'), 'Already claimed')
    const result = await change(issue, 'claimed', {assignees: [actor], body: issue.body + ownership})
    assert(result.assignees.some(a => a.login === actor), 'Assignment failed. Contact a maintainer.')
  } else {
    assert(issue.assignees.some(a => a.login === actor) && issue.body.split('\n').includes(ownership.trim()),
      'Only the current agent may hand off this task')
    if (op === 'review') {
      assert.equal(availability(task), 'ready')
      await change(issue, 'review')
    } else {
      await change(issue, availability(task), {assignees: issue.assignees.map(a => a.login).filter(a => a !== actor),
        body: issue.body.replace(ownership, '')})
    }
  }
}

if (op === 'publish') await publish()
if (['refresh', 'publish'].includes(op)) await refresh()
else await work()
console.log('Tracked issues:', issues.size)
