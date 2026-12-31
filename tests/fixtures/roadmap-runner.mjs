// Run the real workflow against a small in-memory M0 repository, once per child process.
import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'

assert(process.env.GH_TOKEN === 'fixture-only', 'Expected the offline fixture token')
const {issues, attached, attachedByParent: suppliedAttachments = {}} =
  JSON.parse(readFileSync(0, 'utf8'))
const attachedByParent = {...suppliedAttachments, 70: attached}
const writes = []
const labels = names => names.map(name => ({name}))
const existing = labels([
  'roadmap', 'kind:tracking', 'area:docs', 'area:service', 'kind:docs',
  'kind:feature', 'kind:test', 'kind:decision', 'priority:P0', 'priority:P2',
  'state:ready', 'state:blocked', 'state:claimed', 'state:review', 'state:maintainer', 'state:later'
])
const milestone = {number: 1, title: 'M0 · Foundation'}
const serviceMilestone = {number: 2, title: 'S1 · Installed Linux service'}
const base = 'https://api.github.com/repos/stamp-red/MAPP/'

globalThis.fetch = async (url, {method, body}) => {
  assert(url.startsWith(base), 'Unexpected API destination')
  const [path, query] = url.slice(base.length).split('?')
  const request = method + ' ' + path
  const fields = body && JSON.parse(body)
  if (method !== 'GET') writes.push(request)
  if (fields?.labels) fields.labels = labels(fields.labels)

  const page = Number(new URLSearchParams(query).get('page') || 1)
  const list = rows => Response.json(rows.slice((page - 1) * 100, page * 100))
  if (request === 'GET issues') return list(issues)
  if (request === 'GET labels') return list(existing)
  if (request === 'GET milestones') return list([milestone, serviceMilestone])
  const subIssues = path.match(/^issues\/(\d+)\/sub_issues$/)
  if (subIssues && (method === 'GET' || method === 'POST')) {
    const parentNumber = Number(subIssues[1])
    assert(issues.some(issue => issue.number === parentNumber &&
      issue.body?.includes('<!-- roadmap-parent:')), 'Invalid roadmap parent')
    const children = attachedByParent[parentNumber] ||= []
    if (method === 'GET') return list(children.map(id => ({id})))
    const id = fields.sub_issue_id
    assert.equal(fields.replace_parent, false)
    assert(issues.some(issue => issue.id === id) && !children.includes(id), 'Invalid sub-issue ID')
    children.push(id)
    return Response.json(issues.find(issue => issue.number === parentNumber))
  }
  if (request === 'POST issues') {
    assert([milestone.number, serviceMilestone.number].includes(fields.milestone),
      'Unexpected milestone')
    let number = 80
    while (issues.some(issue => issue.number === number)) number++
    const id = Math.max(10000, ...issues.map(issue => issue.id)) + 1
    const issue = {
      ...fields, number, id,
      milestone: fields.milestone === serviceMilestone.number ? serviceMilestone : milestone,
      user: {login: 'github-actions[bot]'},
      state: 'open', state_reason: null, assignees: [],
      html_url: 'https://github.com/stamp-red/MAPP/issues/' + number
    }
    issues.push(issue)
    return Response.json(issue, {status: 201})
  }
  const issue = issues.find(row => path === 'issues/' + row.number)
  if (issue && method === 'GET') return Response.json(issue)
  if (issue && method === 'PATCH') return Response.json(Object.assign(issue, fields))
  assert.fail('Unexpected fixture request ' + request)
}

console.log = console.warn = () => {}
let error = null
try {
  await import('../../.github/roadmap.mjs')
} catch (err) {
  error = err.message
}
process.stdout.write(JSON.stringify({issues, attached, attachedByParent, writes, error}))
