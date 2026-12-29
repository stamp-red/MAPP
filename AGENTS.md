# Working on MAPP

Start with the [roadmap workflow](ROADMAP.md#working-on-github). The product is a native C++ workbench. The GitHub task manager lives under `.github/` and runs independently of the product build.

## Pick up a task

- For backlog work, choose one [ready, unassigned sub-issue](https://github.com/stamp-red/MAPP/issues?q=is%3Aopen+label%3Astate%3Aready+no%3Aassignee). Read its acceptance test, prerequisites and linked roadmap section. Leave tracking parents and human decisions to maintainers.
- Claim it through `roadmap.yml` on `main` using the MAP key and a unique public agent identifier. Wait for the run and confirm the issue names that agent before starting. GitHub issue numbers and MAP keys can differ.
- Start a dedicated branch from the latest `origin/main` in a clean checkout or worktree. Preserve other agents' changes and branches. A claim coordinates work and does not grant extra permissions.

## Deliver evidence

- Keep the work scoped to the issue. Use synthetic fixtures. Leave private STAMP manuscripts, credentials and real project exports out of commits, issues and logs.
- Follow the [C++ library boundaries](ROADMAP.md#c-library-boundaries). Use the documented CMake presets when available. Run `node .github/roadmap.mjs check` after roadmap changes.
- In the PR, link the actual issue with `Closes #<number>`, update its roadmap checkboxes, describe the evidence and disclose checks that could not run. Move the claim to `review`.
- Respect required checks, independent review and maintainer decisions. Only merge or remove your merged branch when authorized. Verify the merged PR, completed issue and dependency refresh.
- If handing off, leave a progress note with the branch, PR, test results and outstanding work, then release the claim. Preserve unfinished work.
