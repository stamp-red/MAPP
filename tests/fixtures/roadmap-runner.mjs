// Run the real workflow against a small in-memory M0 repository, once per child process.
import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'

assert(process.env.GH_TOKEN === 'fixture-only', 'Expected the offline fixture token')
const {issues, attached} = JSON.parse(readFileSync(0, 'utf8'))
const writes = []
const labels = names => names.map(name => ({name}))
const existing = labels([
  'roadmap', 'kind:tracking', 'area:docs', 'kind:docs', 'kind:decision', 'priority:P0',
  'state:ready', 'state:blocked', 'state:claimed', 'state:review', 'state:maintainer', 'state:later'
])
const milestone = {number: 1, title: 'M0 · Foundation'}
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
  if (request === 'GET milestones') return list([milestone])
  if (request === 'GET issues/70/sub_issues') return list(attached.map(id => ({id})))
  if (request === 'POST issues/70/sub_issues') {
    const id = fields.sub_issue_id
    assert.equal(fields.replace_parent, false)
    assert(issues.some(issue => issue.id === id) && !attached.includes(id), 'Invalid sub-issue ID')
    attached.push(id)
    return Response.json(issues.find(issue => issue.number === 70))
  }
  if (request === 'POST issues') {
    assert.equal(fields.milestone, milestone.number)
    let number = 80
    while (issues.some(issue => issue.number === number)) number++
    const id = Math.max(10000, ...issues.map(issue => issue.id)) + 1
    const issue = {
      ...fields, number, id, milestone, user: {login: 'github-actions[bot]'},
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
process.stdout.write(JSON.stringify({issues, attached, writes, error}))
