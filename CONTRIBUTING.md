# Contributing to MAPP

MAPP is still in the research stage. We don’t have a working product yet, so **we’re holding off on outside pull requests until the first usable release**.

Please follow our [code of conduct](CODE_OF_CONDUCT.md). The [governance guide](GOVERNANCE.md) explains how we decide scope, review changes and approve releases.

For suspected security or privacy issues, [report privately](SECURITY.md). Keep sensitive details out of public issues, comments and pull requests.

## What you can do now

Feedback on the [research](research/README.md) is welcome. If you spot a mistake, [open an issue](https://github.com/stamp-red/MAPP/issues/new) with the paper and result number, a small example using invented data, and the conclusion you expected. Please keep private reports, credentials and real project data out of public issues.

For now, the [roadmap](ROADMAP.md) and its task labels help the project team coordinate development. A task marked `state:ready` is available to the team during this phase.

## Build prerequisites

The [0.1 CLI](ROADMAP.md#first-release-decision) will use C++20. The planned core build needs CMake with CTest and a C++20 compiler. On Windows x64, use MSVC and Ninja. On Linux x64, use GCC. The CLI and core tests will run without Qt.

Run `cmake --workflow --preset check-core` from the repository root. See the [reference tools and build instructions](docs/toolchain.md).

## Once there’s a working release

We’d love your help. Once the first usable version is on the [releases page](https://github.com/stamp-red/MAPP/releases), feel free to fork MAPP, make commits on a branch and open a pull request.

1. Find an [open issue](https://github.com/stamp-red/MAPP/issues) and comment before starting so we can avoid duplicate work. For a new idea, open an issue first.
2. Keep the change focused. Include a small example or test that shows what changed.
3. Open a pull request against `main`. Link the issue, explain how you checked the change and mention anything you couldn’t test.
4. Ask for independent review. Address feedback and run the checks again after changes. Include the rationale and a small public example when changing a comparison result or file format.

## License

MAPP’s software and its accompanying software documentation use the [MIT License](LICENSE). The research collection, artwork and STAMP branding are outside that license. See the [artwork credits](https://github.com/stamp-red/.github/blob/main/ARTWORK.md) for source details.
