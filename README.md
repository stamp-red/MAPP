<p dir="ltr">
<a href="https://github.com/stamp-red"><picture><source media="(max-width: 637px) and (max-resolution: 1.49dppx) and (prefers-reduced-motion: no-preference), (min-width: 768px) and (max-width: 901px) and (max-resolution: 1.49dppx) and (prefers-reduced-motion: no-preference)" srcset="./.github/art/mapp-logo-compact-phone.webp?v=wingbeat1"><source media="(max-width: 637px) and (prefers-reduced-motion: no-preference), (min-width: 768px) and (max-width: 901px) and (prefers-reduced-motion: no-preference)" srcset="./.github/art/mapp-logo-loop-phone.webp?v=wingbeat1"><source media="(max-width: 637px), (min-width: 768px) and (max-width: 901px)" srcset="./.github/art/mapp-logo-phone.webp"><source media="(prefers-reduced-motion: no-preference)" srcset="./.github/art/mapp-logo-loop.webp?v=wingbeat1"><img src="./.github/art/mapp-logo.webp" width="100%" align="top" alt="MAPP. A silver luna moth beneath an eclipse. An open-source C++ tool with a planned live HTTP and HTTPS proxy, traffic inspection and offline comparison. A STAMP project in research. Visit STAMP."></picture></a>
<a href="./ROADMAP.md"><picture><source media="(max-width: 637px) and (prefers-reduced-motion: no-preference), (min-width: 768px) and (max-width: 901px) and (prefers-reduced-motion: no-preference)" srcset="./.github/art/roadmap-loop-phone.webp"><source media="(max-width: 637px), (min-width: 768px) and (max-width: 901px)" srcset="./.github/art/roadmap-phone.webp"><source media="(prefers-reduced-motion: no-preference)" srcset="./.github/art/roadmap-loop.webp"><img src="./.github/art/roadmap.webp" width="33%" align="top" alt="Roadmap"></picture></a><a href="https://github.com/stamp-red/MAPP/tree/main/research#choose-a-paper"><picture><source media="(max-width: 637px) and (prefers-reduced-motion: no-preference), (min-width: 768px) and (max-width: 901px) and (prefers-reduced-motion: no-preference)" srcset="./.github/art/research-loop-phone.webp"><source media="(max-width: 637px), (min-width: 768px) and (max-width: 901px)" srcset="./.github/art/research-phone.webp"><source media="(prefers-reduced-motion: no-preference)" srcset="./.github/art/research-loop.webp"><img src="./.github/art/research.webp" width="34%" align="top" alt="Research"></picture></a><a href="https://github.com/stamp-red/.github/blob/main/DOWNLOADS.md"><picture><source media="(max-width: 637px) and (prefers-reduced-motion: no-preference), (min-width: 768px) and (max-width: 901px) and (prefers-reduced-motion: no-preference)" srcset="./.github/art/downloads-loop-phone.webp"><source media="(max-width: 637px), (min-width: 768px) and (max-width: 901px)" srcset="./.github/art/downloads-phone.webp"><source media="(prefers-reduced-motion: no-preference)" srcset="./.github/art/downloads-loop.webp"><img src="./.github/art/downloads.webp" width="33%" align="top" alt="Download"></picture></a>
</p>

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
