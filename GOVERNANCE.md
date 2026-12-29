# How MAPP makes decisions

[@niklasxi](https://github.com/niklasxi) is the contact for governance questions and owns the 0.1 release decision. Bring proposals for scope, compatibility, licensing, or contributor policy to the [issue tracker](https://github.com/stamp-red/MAPP/issues) with the user impact, options and supporting examples. Use the [private reporting route](SECURITY.md) for sensitive findings.

| Decision | Who is responsible | Where the result belongs |
| --- | --- | --- |
| Scope and contributor policy | @niklasxi, with input from contributors | Roadmap or contributor guide |
| Technical design and evidence | The change author and an independent reviewer, with unresolved decisions referred to @niklasxi | Reviewed PR and a decision record for lasting tradeoffs |
| Data handling and changes to comparison meaning or file formats | A second reviewer checks the public fixtures and privacy impact. @niklasxi resolves disagreements. | PR rationale and compatibility notes |
| Release readiness and publication | @niklasxi reviews the evidence and makes the release decision | Milestone decision and release notes |

The [roadmap](ROADMAP.md#maintainer-responsibilities) describes what each area reviews. A team member or agent can claim a ready task and submit changes. A claim gives no authority to make maintainer decisions. A human maintainer records approval on tasks marked `kind:decision`. Required checks and independent review apply before merge.

Keep disagreements focused on the evidence. Record the options and the reason for the final choice in the issue or decision record so others can revisit it when the evidence changes. Follow the [code of conduct](CODE_OF_CONDUCT.md).
