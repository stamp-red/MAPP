<p>
<a href="https://github.com/stamp-red/MAPP" title="MAPP on GitHub"><picture><source media="(prefers-reduced-motion: reduce)" srcset="./mapp-still.webp"><img src="./mapp.webp" width="100%" align="top" alt="MAPP — A flock passes across an eclipse. Open the project repository."></picture></a>
<picture><source media="(prefers-reduced-motion: reduce)" srcset="https://raw.githubusercontent.com/stamp-red/.github/main/profile/glide-still.svg?v=993a1ec973"><img src="https://raw.githubusercontent.com/stamp-red/.github/main/profile/glide.svg?v=262678fb9a" width="100%" height="4" alt="" align="right"></picture>
<a href="https://github.com/stamp-red/MAPP/tree/main/research" title="Mathematical foundations"><picture><source media="(max-width: 719px) and (prefers-reduced-motion: reduce)" srcset="./research/art/foundations-mobile-still.webp"><source media="(prefers-reduced-motion: reduce)" srcset="./research/art/foundations-still.webp"><source media="(max-width: 719px)" srcset="./research/art/foundations-mobile.webp"><img src="./research/art/foundations.webp" width="100%" align="top" alt="Research — A moth rises from an open book. Open the collection."></picture></a>
</p>

**When do two security analysis tools give equivalent results?**

We’re starting with the mathematics. For each comparison, we’ll spell out the assumptions, show what we can prove and publish the evidence for what we have to measure.

### MAPP · Mani + PingPlus

Our goal is an open-source workspace where a tester can hand a finding to a defender with enough context to check it. The first question is what that handoff needs to preserve.

Imagine two full logs, each with one marked entry. In one log the mark is on the oldest entry. In the other it is on the newest. The same unmarked arrival evicts the oldest entry in each log. One counter now reads zero. The other still reads one. Yesterday’s correct count was too little information for today’s question.

[See the log model](./research/Papers/STAMP-I-Log-Retention.pdf#page=8) · [Check Theorem 3.2](./research/Proof-Audits/STAMP-I-Log-Retention-Audit.pdf#page=5)

### [The research collection](./research/README.md)

- **What must we keep?** [Log retention](./research/Papers/STAMP-I-Log-Retention.pdf) and [text comparison](./research/Papers/STAMP-II-Text-Comparison.pdf) ask which facts we can still infer from a summary or an ambiguous match.
- **Who still has access?** [Link expiry](./research/Papers/STAMP-III-Link-Expiry.pdf) and [site permissions](./research/Papers/STAMP-IV-Site-Permissions.pdf) separate access to a link from possession of a copy, and current grants from future defaults.
- **What can we conclude?** [Report changes](./research/Papers/STAMP-V-Report-Changes.pdf) and [project isolation](./research/Papers/STAMP-VI-Project-Isolation.pdf) study uncertain identities and the information revealed by a sequence of observations.

### How to review a result

Pick a result and read its assumptions beside the linked audit. A useful correction names the paper and result number, gives a small synthetic example, and shows where the expected and actual conclusions diverge. Please keep real project data and credentials out of public examples.

The papers describe models. Their examples do not establish the behavior or performance of a deployed product.

### Contributing

MAPP is still in research. We welcome feedback on the papers now and will welcome outside pull requests once we have a working release. See [Contributing](./CONTRIBUTING.md) for details.

The [MIT License](./LICENSE) covers MAPP’s software and accompanying software documentation. The research collection, artwork and STAMP branding are excluded.

[STAMP](https://github.com/stamp-red) · Mani + Niklas · Early research
