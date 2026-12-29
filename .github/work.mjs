// Local coordination for a team agent. Run from a checkout of stamp-red/MAPP.
// The current chat implements and tests each task. This helper owns Git/GitHub operations.
import assert from 'node:assert/strict'
import { execFileSync } from 'node:child_process'
import { randomUUID } from 'node:crypto'
import { existsSync, readFileSync, realpathSync } from 'node:fs'
import { join, resolve } from 'node:path'
import { setTimeout as sleep } from 'node:timers/promises'
import { fileURLToPath } from 'node:url'

const repo = 'stamp-red/MAPP'
const url = 'https://github.com/' + repo
const root = fileURLToPath(new URL('../', import.meta.url))
const output = (cwd, program, args) => execFileSync(program, args, {
  cwd, encoding: 'utf8', windowsHide: true, maxBuffer: 32 * 1024 * 1024,
  timeout: 15 * 60_000, stdio: ['ignore', 'pipe', 'pipe']
}).trim()
const gh = (...args) => output(root, 'gh', args)
const gitAt = (cwd, ...args) => output(cwd, 'git', args)
const git = (...args) => gitAt(root, ...args)
const api = endpoint => JSON.parse(gh('api', 'repos/' + repo + '/' + endpoint))
const has = (i, label) => i.labels.some(l => l.name === label)
const states = i => i.labels.map(l => l.name).filter(n => n.startsWith('state:'))
const marker = key => '<!-- roadmap:' + key + ' -->'

export function catalog(tsv, markdown) {
  const links = new Map([...markdown.matchAll(/^\[(MAP-\d{3})\]: https:\/\/github\.com\/stamp-red\/MAPP\/issues\/(\d+)\r?$/gm)]
    .map(([, key, n]) => [key, Number(n)]))
  return tsv.trim().split(/\r?\n/).slice(1).map(row => {
    const [id, stage, area, kind, requires, title, acceptance] = row.split('\t')
    const key = 'MAP-' + id
    const deps = requires === '-' ? [] : requires.split(',').map(d => 'MAP-' + d)
    const priority = stage === 'Future' ? 'P3' : stage === 'M2' ? 'P1' : ['M0', 'M1'].includes(stage) ? 'P0' : 'P2'
    assert(/^\d{3}$/.test(id) && title && acceptance, 'Check catalog row for ' + key)
    const scope = markdown.split(/\r?\n/).filter(l => l.includes('[' + key + '] ') && !l.startsWith('| [' + key + '] |'))
    return { key, stage, kind, area, priority, title, acceptance, scope, number: links.get(key), deps }
  }).filter(task => task.number) // New tasks stay unavailable until their GitHub links land.
}

function validIssue(i, t) {
  return i && !i.pull_request && i.number === t.number && i.user.login === 'github-actions[bot]' &&
    i.body?.includes(marker(t.key)) && has(i, 'roadmap') && !has(i, 'kind:decision') &&
    !has(i, 'kind:tracking') && has(i, 'kind:' + t.kind) && has(i, 'priority:' + t.priority) &&
    t.kind !== 'decision' && t.stage !== 'Future' && i.state === 'open'
}

export function prerequisites(task, tasks, issues) {
  const byKey = new Map(tasks.map(t => [t.key, t]))
  const byNumber = new Map(issues.map(i => [i.number, i]))
  const resolved = new Set()
  const visiting = new Set()
  function completed(key) {
    if (resolved.has(key)) return true
    const dependency = byKey.get(key)
    if (!dependency || visiting.has(key)) return false
    const d = byNumber.get(dependency.number)
    if (!d || d.state !== 'closed' || d.state_reason !== 'completed' || d.pull_request ||
        d.user.login !== 'github-actions[bot]' || !d.body?.includes(marker(key))) return false
    visiting.add(key)
    if (!dependency.deps.every(completed)) return false
    visiting.delete(key)
    resolved.add(key)
    return true
  }
  return task.deps.every(completed)
}

export function eligible(tasks, issues) {
  const byNumber = new Map(issues.map(i => [i.number, i]))
  return tasks.filter(t => {
    const i = byNumber.get(t.number)
    return validIssue(i, t) && !i.assignees.length && states(i).join() === 'state:ready' &&
      !i.body.includes('**Claim**') && prerequisites(t, tasks, issues)
  }).sort((a, b) => a.priority.localeCompare(b.priority) || a.stage.localeCompare(b.stage) || a.key.localeCompare(b.key))
}

export function owns(i, task, actor, agent, state) {
  return validIssue(i, task) && i.assignees.length === 1 && i.assignees[0].login === actor &&
    i.body.split(/\r?\n/).includes('**Claim** · ' + actor + ' / ' + agent) &&
    states(i).join() === 'state:' + state
}

export function verifyPR(pr, {branch, sha, actor, number, base}) {
  assert(pr.state === 'OPEN' && !pr.isDraft && !pr.isCrossRepository, 'Expected an open same-repo PR')
  assert(pr.author.login === actor && pr.baseRefName === 'main' && pr.headRefName === branch, 'Wrong PR owner or branch')
  assert(pr.baseRefOid === base && pr.headRefOid === sha, 'Base or reviewed commit changed')
  assert(pr.body.split(/\r?\n/).includes('Closes #' + number), 'Missing exact issue link')
  assert.deepEqual(pr.closingIssuesReferences?.map(i => i.url), [url + '/issues/' + number],
    'The PR must close only its own task')
  assert(!pr.reviewDecision || pr.reviewDecision === 'APPROVED', 'An outstanding review blocks merge')
  assert(pr.mergeStateStatus === 'CLEAN', 'PR is not cleanly mergeable')
}

export function verifyChecks(checks) {
  assert(checks.some(c => c.workflow === 'MAPP checks' && c.name === 'MAPP checks' &&
    c.event === 'pull_request' && c.bucket === 'pass'), 'Missing successful MAPP checks')
  assert(checks.every(c => c.bucket === 'pass' || c.bucket === 'skipping'), 'Pending or failed checks')
}

function dispatch(operation, key, agent) {
  const result = gh('workflow', 'run', 'roadmap.yml', '-R', repo, '--ref', 'main',
    '-f', 'operation=' + operation, '-f', 'task=' + key, '-f', 'agent=' + agent)
  const run = result.match(/github\.com\/stamp-red\/MAPP\/actions\/runs\/(\d+)/)
  assert(run, 'Use a GitHub CLI version that returns the workflow run URL. Check Actions before retrying.')
  console.error(result)
  gh('run', 'watch', run[1], '--exit-status', '--interval', '3', '-R', repo)
}

function validateOrigin() {
  for (const flags of [[], ['--push']]) {
    const origin = git('remote', 'get-url', ...flags, '--all', 'origin')
    assert(/^(?:https:\/\/github\.com\/|git@github\.com:)stamp-red\/MAPP(?:\.git)?$/i.test(origin),
      'Use the stamp-red/MAPP origin')
  }
}

function branches(t, agent) {
  assert(/^mapp-[a-f0-9]{16}$/.test(agent), 'Invalid agent ID')
  return {dir: join(root, '.mapp-work', agent), branch: 'work/' + t.key.toLowerCase() + '-' + agent}
}

function verifyWorkspace(dir, branch) {
  assert(realpathSync(dir) === realpathSync(gitAt(dir, 'rev-parse', '--show-toplevel')))
  assert(realpathSync(root) === realpathSync(resolve(dir, '..', '..')), 'Unexpected worktree location')
  assert.equal(gitAt(dir, 'branch', '--show-current'), branch)
  assert.equal(gitAt(dir, 'status', '--porcelain'), '', 'Commit the scoped changes first')
}

const listIssues = () => JSON.parse(gh('api', '--paginate', '--slurp',
  'repos/' + repo + '/issues?state=all&per_page=100')).flat()

async function start(tasks, actor, preview) {
  const ready = eligible(tasks, listIssues())
  if (preview) return ready.map(({key, number, title}) => ({key, number, title}))
  for (const task of ready) {
    const agent = 'mapp-' + randomUUID().replaceAll('-', '').slice(0, 16)
    const {dir, branch} = branches(task, agent)
    assert(!existsSync(dir))
    console.error('Claiming', task.key, agent)
    try {
      dispatch('claim', task.key, agent)
    } catch (error) {
      // Only a confirmed lost race permits choosing a different issue.
      const current = api('issues/' + task.number)
      if (current.assignees.length && !current.body.includes(' / ' + agent)) continue
      throw error
    }
    assert(owns(api('issues/' + task.number), task, actor, agent, 'claimed'), 'Claim was not confirmed')
    try {
      git('worktree', 'add', '--no-track', '-b', branch, dir, 'origin/main')
    } catch (error) {
      dispatch('release', task.key, agent)
      throw error
    }
    return {agent, dir, branch, base: gitAt(dir, 'rev-parse', 'HEAD'), ...task}
  }
  return {status: 'No eligible tasks. Stop this batch.'}
}

const view = n => JSON.parse(gh('pr', 'view', String(n), '-R', repo, '--json',
  'state,isDraft,isCrossRepository,author,baseRefName,headRefName,baseRefOid,headRefOid,body,closingIssuesReferences,reviewDecision,mergeStateStatus,mergedAt,url'))

function submit(task, actor, agent, dir, branch, issue, sha) {
  const claimed = owns(issue, task, actor, agent, 'claimed')
  assert(claimed || owns(issue, task, actor, agent, 'review'), 'You do not own this issue')
  const base = git('rev-parse', 'origin/main')
  assert(sha !== base && git('merge-base', base, sha) === base, 'Update this task from main and rerun tests')
  git('diff', '--check', base, sha)
  const notesFile = join(root, '.mapp-work', agent + '.md')
  const notes = readFileSync(notesFile, 'utf8').trim()
  assert(notes.length >= 40 && /^## Verification$/m.test(notes), 'Supply PR notes with a Verification section')
  assert(!/\b(?:clos(?:e[sd]?|ing)|fix(?:es|ed)?|resolve[sd]?)\s+(?:[\w./:-]+)?#\d+/i.test(notes),
    'Leave issue closure to the helper')
  const body = 'Closes #' + task.number + '\n\n' + notes
  const prs = JSON.parse(gh('pr', 'list', '-R', repo, '--head', branch, '--base', 'main',
    '--state', 'open', '--json', 'number,author,isCrossRepository'))
  assert(prs.length <= 1 && prs.every(p => p.author.login === actor && !p.isCrossRepository))
  gitAt(dir, 'push', '-u', 'origin', 'HEAD:refs/heads/' + branch)
  let number = prs[0]?.number
  if (number) {
    gh('pr', 'edit', String(number), '-R', repo, '--body', body)
  } else {
    const created = gh('pr', 'create', '-R', repo, '--base', 'main', '--head', branch,
      '--title', task.key + ' ' + task.title, '--body', body)
    number = Number(created.match(/\/pull\/(\d+)/)?.[1])
    assert(Number.isSafeInteger(number), 'Check PR creation before retrying')
  }
  const pr = view(number)
  assert(pr.headRefOid === sha && pr.headRefName === branch && pr.author.login === actor)
  if (claimed) dispatch('review', task.key, agent)
  assert(owns(api('issues/' + task.number), task, actor, agent, 'review'))
  return {pr: number, url: pr.url, sha, base, agent, branch}
}

export function checkPaths(paths) {
  const sensitive = /^(?:\.github\/(?:workflows\/|actions\/|roadmap\.|work\.)|\.agents\/|\.codex\/|AGENTS\.md$|LICENSE$|CODEOWNERS$|\.github\/CODEOWNERS$)/i
  assert(!paths.some(path => sensitive.test(path)), 'Automation, permissions or policy changes require maintainer review')
}

async function land(tasks, task, actor, agent, dir, branch, sha, prNumber, reviewedSha, email) {
  assert(/^[1-9]\d*$/.test(prNumber) && reviewedSha === sha, 'Review the exact task HEAD first')
  const base = git('rev-parse', 'origin/main')
  const context = {branch, sha, base, actor, number: task.number}
  assert.equal(git('merge-base', base, sha), base, 'Main moved. Update, retest and review again.')
  checkPaths(git('diff', '--name-only', '-z', '--no-renames', base, sha).split('\0'))
  assert(owns(api('issues/' + task.number), task, actor, agent, 'review'), 'Stale or missing review claim')
  // Only wait on the caller's own task PR. No approval or administrative override.
  const before = view(prNumber)
  assert(before.headRefOid === sha && before.headRefName === branch && before.baseRefName === 'main')
  gh('pr', 'checks', prNumber, '-R', repo, '--watch', '--fail-fast', '--interval', '6')
  const checks = JSON.parse(gh('pr', 'checks', prNumber, '-R', repo, '--json', 'workflow,name,event,bucket'))
  verifyChecks(checks)
  assert(prerequisites(task, tasks, listIssues()), 'A prerequisite is no longer completed')
  verifyPR(view(prNumber), context)
  assert(owns(api('issues/' + task.number), task, actor, agent, 'review'))
  assert.equal(api('commits/main').sha, base, 'Main moved while checking the PR')
  assert.equal(gitAt(dir, 'rev-parse', 'HEAD'), sha)
  gh('pr', 'merge', prNumber, '--squash', '--match-head-commit', sha, '--author-email', email, '-R', repo)
  const pr = view(prNumber)
  assert(pr.state === 'MERGED' && pr.mergedAt && pr.headRefOid === sha && pr.baseRefName === 'main',
    'Merge pending. Keep the worktree and branch.')
  for (let n = 0; n < 12; n++) {
    const issue = api('issues/' + task.number)
    if (issue.state === 'closed' && issue.state_reason === 'completed') break
    assert(n < 11, 'PR merged but issue closure was not confirmed. Preserve branch.')
    await sleep(2500)
  }
  verifyWorkspace(dir, branch)
  assert.equal(gitAt(dir, 'rev-parse', 'HEAD'), sha)
  const ref = 'refs/heads/' + branch
  const remote = git('ls-remote', '--heads', 'origin', ref)
  if (remote) {
    assert.equal(remote.split(/\s/)[0], sha, 'The remote task branch advanced')
    git('push', '--force-with-lease=' + ref + ':' + sha, 'origin', ':' + ref)
  }
  assert.equal(git('ls-remote', '--heads', 'origin', ref), '')
  git('worktree', 'remove', dir)
  git('update-ref', '-d', ref, sha)
  git('fetch', 'origin', 'main')
  // Handles closures for which no issue event ran. Wait before selecting the next task.
  dispatch('refresh', task.key, agent)
  return {merged: pr.url, closed: task.number, cleaned: branch}
}

async function main([command, agent, prNumber, reviewedSha]) {
  assert(['preview', 'next', 'submit', 'land'].includes(command), 'Use preview, next, submit or land')
  validateOrigin()
  const actor = gh('api', 'user', '--jq', '.login')
  const email = git('config', 'user.email')
  if (command !== 'preview') {
    assert(email.toLowerCase().replace(/^\d+\+/, '') === actor.toLowerCase() + '@users.noreply.github.com',
      'Set the repository Git email to the signed-in GitHub account’s noreply address')
  }
  git('fetch', 'origin', 'main')
  const tasks = catalog(git('show', 'origin/main:.github/roadmap.tsv'), git('show', 'origin/main:ROADMAP.md'))
  if (command === 'preview' || command === 'next') return start(tasks, actor, command === 'preview')
  assert(/^mapp-[a-f0-9]{16}$/.test(agent), 'Invalid agent ID')
  const dir = join(root, '.mapp-work', agent)
  const branch = gitAt(dir, 'branch', '--show-current')
  const task = tasks.find(t => branches(t, agent).branch === branch)
  assert(task, 'Unexpected branch or task')
  verifyWorkspace(dir, branch)
  const sha = gitAt(dir, 'rev-parse', 'HEAD')
  const issue = api('issues/' + task.number)
  if (command === 'submit') return submit(task, actor, agent, dir, branch, issue, sha)
  return land(tasks, task, actor, agent, dir, branch, sha, prNumber, reviewedSha, email)
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  main(process.argv.slice(2)).then(result => console.log(JSON.stringify(result, null, 2))).catch(error => {
    console.error('Stopped. Check the claim, PR and worktree before retrying.')
    console.error(error.stderr || error.message)
    process.exitCode = 1
  })
}
