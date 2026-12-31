<p dir="ltr">
<a href="https://github.com/stamp-red"><picture><source media="(prefers-reduced-motion: no-preference)" srcset="./.github/art/continuous/00-00.gif"><img src="./.github/art/continuous/00-00.png" width="100%" align="top" alt="MAPP — An open-source alternative to Burp Suite for web security testing. A STAMP project."></picture></a>
<a href="https://github.com/stamp-red/MAPP/blob/main/ROADMAP.md"><picture><source media="(prefers-reduced-motion: no-preference)" srcset="./.github/art/continuous/01-00.gif"><img src="./.github/art/continuous/01-00.png" width="33%" align="top" alt="Roadmap"></picture></a><a href="https://github.com/stamp-red/MAPP/tree/main/research"><picture><source media="(prefers-reduced-motion: no-preference)" srcset="./.github/art/continuous/01-01.gif"><img src="./.github/art/continuous/01-01.png" width="34%" align="top" alt="Research"></picture></a><a href="https://github.com/stamp-red/.github/blob/main/DOWNLOADS.md"><picture><source media="(prefers-reduced-motion: no-preference)" srcset="./.github/art/continuous/01-02.gif"><img src="./.github/art/continuous/01-02.png" width="33%" align="top" alt="Download"></picture></a>
<a href="https://github.com/stamp-red/MAPP"><picture><source media="(prefers-reduced-motion: no-preference)" srcset="./.github/art/continuous/02-00.gif"><img src="./.github/art/continuous/02-00.png" width="100%" align="top" alt="Inspect traffic. Compare evidence. Share reproducible findings."></picture></a>
</p>

[Roadmap](./ROADMAP.md) · [Research](./research) · [Download](https://github.com/stamp-red/.github/blob/main/DOWNLOADS.md)

## Desktop concepts

A preview of the planned native workbench. **History** keeps captured traffic beside its request and response. **Proxy** lets you edit intercepted messages, forward or drop them, and send a copy to Replay or Intruder.

<a href="./concept-art/history-v2.png"><img src="./concept-art/history-v2.png" width="49%" alt="MAPP History concept with a traffic table, request and response inspectors, and Intruder in the navigation"></a>
<a href="./concept-art/proxy.png"><img src="./concept-art/proxy.png" width="49%" alt="MAPP Proxy concept with an intercepted request open, an editing view, Forward and Drop controls, and a queue of paused messages"></a>

[View the full gallery, including Welcome](./concept-art/README.md) · [Follow the roadmap](./ROADMAP.md)

These are design concepts using fictional data. Implementation progress is tracked in the [coverage register](./docs/coverage.md).

<details>
<summary>Project notes and feedback</summary>

### MAPP · Mani + PingPlus

We’re building an open-source C++ alternative to Burp Suite with a live HTTP/HTTPS proxy. Intercept, inspect and edit requests and responses, keep searchable traffic history, and share comparisons a teammate can verify offline. The [proxy roadmap](./ROADMAP.md#live-intercepting-proxy) includes HTTP/2, WebSockets, browser setup, match-and-replace rules and manual replay.

MAPP is in research. The [first planned release](./ROADMAP.md#release-plan) is a command-line tool for comparing two local text files. You can [download the six papers and their proof audits](https://github.com/stamp-red/.github/blob/main/DOWNLOADS.md) today.

### When do two security analysis tools give equivalent results?

The answer depends on what you ask the tools to compare and which details they keep. Our [research collection](./research/README.md#choose-a-paper) covers log retention, text comparison, link expiry, site permissions, report changes and project isolation. The papers describe mathematical models. We haven’t measured a working application yet.

### Feedback

To report a mistake, [open an issue](https://github.com/stamp-red/MAPP/issues/new) with the paper and result number, a small invented example and the conclusion you expected. Keep private data and credentials out of public issues. We’ll welcome outside pull requests after the first usable release. See [Contributing](./CONTRIBUTING.md).

The [MIT License](./LICENSE) covers MAPP’s software and accompanying software documentation. It excludes the research collection, artwork and STAMP branding.

[STAMP](https://github.com/stamp-red) · [Project logo](./.github/art/mapp-avatar.png) · [Original eclipse animation](./mapp.webp) · [Still image](./mapp-still.webp)

</details>
