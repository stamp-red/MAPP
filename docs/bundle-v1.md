# Portable evidence · Bundle v1 prototype

A recipient can check **one ordered sequence comparison** using only the two approved texts and the rules below. The [public delivery example](../fixtures/bundle-v1/DIFF-01.mappbundle) contains fictional data. Its [file grammar](../schemas/bundle-v1.abnf) and [independent C++20 reader](../reference/bundle.cpp) are public alongside it.

## Reproduce the delivery result

Run from the repository root with the [core tools](toolchain.md).

```sh
cmake --preset core-debug
cmake --build --preset core-debug --target mapp_bundle_reference
build/core-debug/mapp_bundle_reference fixtures/bundle-v1/DIFF-01.mappbundle
ctest --preset core-debug -R '^bundle_reference$' --no-tests=error
```

The reader also compiles alone with `c++ -std=c++20 reference/bundle.cpp -o bundle-reader`. It links only the standard library. Give the recipient that source file, this specification, the grammar and a copy of the example directory. No MAPP installation, project database or network connection is required.

The [left text](../fixtures/bundle-v1/DIFF-01.mappbundle/left.txt) has two copies of `standard` followed by `express`. The [right text](../fixtures/bundle-v1/DIFF-01.mappbundle/right.txt) has one copy of each. Both right lines match in order, and two is the largest possible count because the right side ends there. Either left copy of `standard` can participate. This supports one deletion without identifying which copy was removed.

The reader computes this output independently and checks every byte of [result.txt](../fixtures/bundle-v1/DIFF-01.mappbundle/result.txt).

```text
completion exact
conclusion different
left 3
right 2
retained 2
deletions 1
insertions 0
The ordered line values differ.
```

In a separate copy, omit `right.txt` and run the reader on that directory. Expect exit 3, empty stdout and `Incomplete bundle, missing right.txt` on stderr. A zero-byte file would instead supply a present, empty sequence. The [automated test](../tests/bundle_reference.py) exercises every missing member, including declared commentary, and checks changed inputs, a wrong stored count, unsupported rules, empty files, line endings, Unicode and limits.

## Directory schema

Bundle v1 uses a flat directory conventionally named `<label>.mappbundle`. The label has no meaning in the comparison. Use the exact names below, regular files only and no extra entries. All files hold valid UTF-8, at most 4,096 bytes per file including terminators. The [ABNF grammar](../schemas/bundle-v1.abnf) uses case-sensitive literals. The manifest and result require the listed order, single ASCII spaces, LF after every line and no BOM.

| Entry | Contract |
| --- | --- |
| [manifest.txt](../fixtures/bundle-v1/DIFF-01.mappbundle/manifest.txt) | Declare bundle version 1, the [Lines v1 profile](lines-v1.md), its exact [options](../libs/model/include/mapp/profile.hpp), both input roles, result and commentary choice. Reject an unknown version, profile or option set. |
| `left.txt`, `right.txt` | Complete approved text sequences, each with at most 256 lines. Address an occurrence by side and one-based ordinal. Keep its original zero-based UTF-8 byte range and terminator available from the source bytes. |
| `result.txt` | Expected completion, conclusion, counts and a fixed plain-text explanation. Counts are decimal integers from 0 to 256 without leading zeroes. Only an exact result is representable here. |
| [commentary.txt](../fixtures/bundle-v1/DIFF-01.mappbundle/commentary.txt) | Include this nonempty, separately reviewed text only with `commentary reviewed commentary.txt`. Otherwise use `commentary none` and omit the file. Treat it as inert data. It cannot change the comparison. |

Review both sequences and any commentary specifically for this recipient. Local retention approval alone grants no permission to share. Leave out paths, project IDs, original archives and unreviewed content. If either complete sequence cannot be shared, the comparison lacks the required evidence. Never substitute an empty file, nearby excerpt or a saved verdict.

## Bundle-local references

The sender calls [`project_lines`](../libs/evidence/include/mapp/projection.hpp) with a frozen selection for one recipient. The caller must keep the selected text and review decisions unchanged during this synchronous call. The output owns its bytes and occurrence index.

- **Choose the two sequences.** Each field defaults to omission. Explicitly approve both complete texts. A missing or withheld side stops projection. An approved zero-byte sequence has no lines.
- **Review commentary separately.** An omitted note contributes no bytes, filename or digest. Only the exact approved text goes into `commentary.txt`. A selected but missing or empty note stops projection.
- **Keep local context private.** For a saved observation, `RecipientText::saved` takes only available saved text. Original octets, row numbers, route labels, fields and case metadata stay local. The selection needs no source path, workstation name, project ID or notebook author. Review the text itself for private details before approving it. Projection preserves every approved byte and does no pattern-based redaction.

The manifest names the members. An occurrence uses the side and a one-based ordinal within its member. For example, the two copies of `standard` in the public fixture resolve separately as left 1 and left 2. `LineProjection::resolve` returns the occurrence with its half-open byte range and terminator, or no occurrence for an invalid ID. Ranges start at zero in the named member. A recipient can reconstruct the same IDs from the two sequences alone. No extra index file travels with the bundle.

The [synthetic test](../tests/bundle_projection.cpp) scans the whole frame and member names for eight excluded markers, varies local metadata and resolves every line against the emitted bytes. Run `cmake --build --preset core-debug --target test_bundle_projection` and `ctest --preset core-debug -R '^bundle_projection$' --no-tests=error`.

## Choose an export mode

Pass the recipient's frozen selection and an explicit `ExportMode` to [`export_lines`](../libs/evidence/include/mapp/projection.hpp). Only `LineProjection` and `LineSummary` carry exportable content. Each owns its output.

| Choice | Both complete sequences approved | Either sequence unavailable or omitted |
| --- | --- | --- |
| `reproducible` | `LineProjection` contains the canonical frame, including both sequences, versioned rules and the computed result. | `SummaryOnly` names the missing side or sides. Show this reason to the sender. No file is produced. |
| `summary` | `LineSummary::text` contains the recomputed result and explains that independent recomputation requires the omitted sequences. | The text identifies the missing inputs, reports an incomplete comparison and leaves the conclusion unknown. |

For example, omit the right sequence in the [delivery example](#reproduce-the-delivery-result). A bundle request stops. The sender can restore the sequence and approve it, or explicitly choose a summary. In the latter case the recipient gets this UTF-8 text when commentary is omitted.

```text
MAPP summary · Lines v1
Only a summary is available. The approved right sequence is missing.
Independent recomputation requires both complete sequences.
completion incomplete
conclusion unknown
```

Send a summary as plain text. It contains neither source sequence and cannot be opened as a reproducible bundle. No local verdict or counts carry over when evidence is missing. Both modes include explicitly reviewed commentary only. In a summary it follows the result under **Reviewed commentary**. A requested but unavailable note, invalid approved text, an exceeded input limit or unsupported rules return a `SerializeError` without exportable content.

Run `cmake --build --preset core-debug --target test_bundle_export` and `ctest --preset core-debug -R '^bundle_export$' --no-tests=error` for the [delivery checks](../tests/bundle_export.cpp).

## Review a redacted comparison

Suppose two fictional delivery records differ only in their shipping option. Comparing that field locally finds a difference. Withhold the right option and the recipient can no longer check the claim. Lines v1 requires both complete fields. Treat a redacted field as absent, even if a viewer draws a placeholder for it.

| Audience | What they see after redaction |
| --- | --- |
| Local reviewer | The original comparison differs. The recipient comparison is incomplete because required input is missing. |
| Recipient of an explicitly chosen summary | The right sequence is missing, independent recomputation is unavailable and the conclusion is unknown. The local finding and counts stay private. |

Use one [`ExportReview`](../libs/evidence/include/mapp/export_review.hpp) per recipient.

1. Call `prepare(selection, mode)` on every edit. Keep the locally available text in the frozen selection and use `Disclosure::omit` to withhold a field. The review runs the same Lines v1 calculation as the serializer. Only approved fields enter the recipient comparison.
2. Show `explanation()` locally alongside the candidate. A reproducible request with missing evidence has no approvable bytes. Selecting summary requires a new review. A complete but empty field remains a real input.
3. Pass the exact preview the reviewer saw to `approve`. Preparing a replacement invalidates the previous decision even if the new output looks identical. Call `invalidate()` on cancellation or a recipient switch.
4. Immediately before publication, call `approved_bytes(current, mode)`. This rechecks the approved inputs, commentary, mode, profile and local comparison. A mismatch clears approval. Only the returned bytes belong in the recipient document.

Run `cmake --build --preset core-debug --target test_bundle_review` and `ctest --preset core-debug -R '^bundle_review$' --no-tests=error` for the [synthetic review checks](../tests/bundle_review.cpp).

## Prepare a review packet

A local packet pairs a named selection with one question. For example, “Delivery options” might ask “Did pickup replace express?” If the selection contains three records but the question compares rows 4 and 1, keep row 3 outside the bundle. The local inventory lists included texts by source ordinal, omitted records and field categories, and relevant notebook results by result number. The comparison still uses row 4 as A and row 1 as B.

1. Give [`ReviewPacket`](../libs/evidence/include/mapp/packet.hpp) the selected rows from one frozen revision, both source ordinals and any selected notebook notes. Keep these inputs alive during each call. The selection accepts up to 4,096 rows and notes combined. The local name and question each accept up to 1,024 UTF-8 bytes.
2. Choose each complete text explicitly. Both start withheld. Only nonempty Lines v1 notes citing this project, revision and ordered pair are relevant. To share one, review its text separately and supply its result number. The selection name, question, source identifiers, omitted field values, authors and tags stay local.
3. Call `prepare` on each edit. Show the inventory and the recipient preview together. An ambiguous reference or an unrelated commentary choice stops preparation. A withheld or unavailable text leaves no approvable bundle. This workflow requires reproducible evidence.
4. Call `approve` with that exact preview, then `approved_bytes` with the current selection. Changes to the inventory or approved content invalidate approval. Use `invalidate` on cancellation or when changing recipients. Only the returned frame goes to the recipient.

Run `cmake --build --preset core-debug --target test_bundle_packet` and `ctest --preset core-debug -R '^bundle_packet$' --no-tests=error` for the [mixed selection example](../tests/bundle_packet.cpp).

## Read an offline report

After [review](#review-a-redacted-comparison), call [`render_report(review, current, mode)`](../libs/evidence/include/mapp/report.hpp) to get a standalone UTF-8 HTML document. It calls `approved_bytes` before rendering. If the approval is missing or stale, it returns no document. Only the approved export supplies content. The local explanation stays private.

The first heading asks whether the ordered lines agree. The answer and limits precede the approved result. A reproducible report includes both sequences. A summary excludes both, even if they were available for the comparison. With a missing input the conclusion is **unknown**. Reviewed commentary appears separately. Supplied text is inert, with a zero byte shown as `\x00`. Keep the original bundle for exact bytes and independent checks.

Generate two fictional delivery reports from the repository root.

```sh
cmake --preset core-debug
cmake --build --preset core-debug --target test_bundle_report
ctest --preset core-debug -R '^bundle_report$' --no-tests=error
build/core-debug/test_bundle_report delivery > build/delivery-report.html
build/core-debug/test_bundle_report redacted > build/redacted-report.html
```

Open either file locally while offline. Use **Tab** and **Shift+Tab** to move between links and **Enter** to jump to a heading. **Back to question** returns to the start. In the first example, the delivery option changed from Express to Pickup. In the second, the right sequence is missing. Neither the delivery options nor the local difference should appear.

The [HTML checks](../tests/bundle_report.py) inspect the heading order, internal links, resource policy, escaped content and omissions. With a Qt desktop build, run `QT_QPA_PLATFORM=offscreen build/ui/apps/desktop/test_desktop offlineReport` (adjust the build path as needed). The [keyboard test](../apps/desktop/test.cpp) follows the links in both modes and counts resource requests. Expect zero. In a browser's Network panel, reloading the local file and following its links should show no external requests.

## Print a reviewed report

Use the same approved [offline report](#read-an-offline-report) for screen and print. The answer stays with the scope, missing-input warning, source references and approved result. In a reproducible report, read `left.txt` before `right.txt`. Each table gives the one-based line number, literal value and terminator. An empty row with LF differs from an empty file. Commentary follows the tables only when approved.

Print styles request light paper, repeating table headings, unsplit short rows and page numbers. Pagination and page counters depend on the print engine. Check print preview before sharing and turn off browser-added headers and footers that could include a local path. Keep the approved bundle to verify the result independently.

For a UTF-8 alternative pass `ReportFormat::plain_text` as the fourth argument to `render_report`. Supply the same export mode and current selection. The text version labels every row with its filename, ordinal and ending. A line beginning with `| ` belongs to reviewed commentary. Both formats show backslashes as `\\` and ASCII control bytes as `\xNN`, preserving line feeds between commentary lines. NEL (U+0085), LINE SEPARATOR (U+2028) and PARAGRAPH SEPARATOR (U+2029) appear as `\u0085`, `\u2028` and `\u2029` rather than starting a new line. For example, a literal backslash followed by `u2028` appears as `\\u2028`. These display escapes do not change the approved bytes. Neither format recovers omitted text when the approval covers only a summary.

Generate these examples with the [test executable](../tests/bundle_report.cpp) built above.

```sh
build/core-debug/test_bundle_report delivery text > build/delivery-report.txt
build/core-debug/test_bundle_report redacted text > build/redacted-report.txt
build/core-debug/test_bundle_report long > build/long-report.html
build/core-debug/test_bundle_report long text > build/long-report.txt
QT_QPA_PLATFORM=offscreen build/ui/apps/desktop/test_desktop offlineReport printReport
```

Compare the long example on screen, across print page boundaries and in plain text. Expect Before-1 through Before-256, then After-1 through After-256 with no private note. The [Qt check](../apps/desktop/test.cpp) compares all 512 rows by position in continuous and paginated layouts. It also checks the summary with a missing right sequence. This test covers Qt's document layout. Browser print preview, physical printers and assistive technology require separate checks.

## Recompute the result

1. Split each text at LF or CRLF, consuming the longest terminator. Emit the content of each terminated line, even when empty, then any nonempty suffix. Preserve lone CR, case, spacing, a leading BOM, Unicode composition and repeats. Compare line content by exact UTF-8 bytes.
2. Let `m` and `n` count left and right lines. Set `D(i,0) = D(0,j) = 0`. For matching lines at one-based positions `i,j`, set `D(i,j) = D(i−1,j−1) + 1`. Otherwise take the larger of `D(i−1,j)` and `D(i,j−1)`. The optimum `k = D(m,n)` counts the largest sequence of equal pairs increasing on both sides.
3. Emit `left m`, `right n`, `retained k`, `deletions m−k` and `insertions n−k` with the computed numbers. Use `agree` and the explanation ending in `agree.` only for `m = n = k`. Otherwise use `different` and `differ.`. Compare this complete serialization against the supplied result.

The reader's exit status describes reproduction. A matching result returns 0 even when the comparison concludes `different`. A conflicting result returns 1. Invalid input or an unsupported manifest returns 2, missing members or exceeded budgets return 3, and storage failures return 4. Only successful reproduction prints the computed answer.

The standalone reader checks a stable local directory. It does not unpack archives, verify authorship, authenticate commentary, or detect changes that leave the comparison unchanged. To check the member digests too, use the [frame verifier](#verify-a-frame-offline).

## Canonical frame

The [`mapp_evidence` serializer](../libs/evidence/include/mapp/bundle.hpp) accepts two complete approved sequences and optional reviewed commentary. It supports Bundle v1 with the exact Lines v1 profile above. It recomputes the result from these inputs. A missing side, invalid UTF-8, empty declared commentary, exceeded limit or unsupported version or options yields an error with no partial output. A present empty sequence is valid.

`mapp::evidence::serialize` returns the directory members together in one uncompressed byte string. The frame starts with this inventory, shown schematically for a comparison without commentary.

```text
mapp-frame 1
entries 4
entry manifest.txt <length> <digest>
entry left.txt <length> <digest>
entry right.txt <length> <digest>
entry result.txt <length> <digest>

```

1. Write ASCII with one space between fields, no BOM, one LF after each line and one extra LF after the last entry. Counts and byte lengths are unsigned decimal with no leading zeroes except `0`. Reviewed commentary changes the count to `5` and adds `entry commentary.txt <length> <digest>` last.
2. Each digest is the 64 lowercase hexadecimal digits of SHA-256 over that member alone, including any terminators. A digest covers the exact bytes even when two line ending choices produce the same comparison. These digests help detect accidental changes. They establish neither authorship nor independent agreement with the result.
3. Append the members in inventory order immediately after the blank line. The lengths delimit the payloads. There are no separators, padding, local paths, timestamps or trailing bytes. Preserve the approved UTF-8 content exactly, including embedded zeroes, line endings and Unicode composition. The returned offsets count bytes from zero at the start of the frame.
4. The inventory, including its blank line, is limited to 1,024 bytes. Apply the directory limits of 4,096 bytes per member and 256 lines per sequence. At most five members fit within the 21,504-byte frame budget.

Run the [independent byte check](../tests/bundle_serialization.py) from the repository root. It builds the expected frame from the public fixture using Python's standard library, compares two working directories and changes one retained value.

```sh
cmake --preset core-debug
cmake --build --preset core-debug --target test_bundle_serialization mapp_bundle_reference
ctest --preset core-debug -R '^bundle_(serialization|reference)$' --no-tests=error
```

## Validate before display

Read at most 21,505 bytes, including one extra byte to detect an oversized file. Pass those bytes to [`mapp::evidence::validate_frame`](../libs/evidence/include/mapp/frame.hpp). A failure returns a `FrameError` without any displayable members.

1. Check the frame version, inventory budget, count and exact ordered filenames. A duplicate, path, unexpected name, noncanonical length or malformed digest stops the read. No name is used as a filesystem path.
2. Check all byte ranges before decoding the first member. Frame v1 supports no compression, so the declared lengths must cover the entire remaining input exactly. The reader rejects missing bytes, trailing data and entries over the size limit.
3. Check UTF-8, sequence line budgets and agreement between manifest references and the inventory. Only then retain the complete original bytes and expose the members.

On success, `ValidatedFrame::member` borrows the exact source bytes. An empty observation is present. An undeclared member has no value. `render_html` returns a preformatted fragment with the selected text escaped, so `<b>tea</b>` appears literally with its brackets. It shows a zero byte as `\x00`. The [display test](../tests/bundle_frame.py) parses the emitted HTML and checks the text and all element names.

These checks establish structure only. They leave the supplied digest values, profile support, comparison and authorship unverified.

```sh
cmake --preset core-debug
cmake --build --preset core-debug --target test_bundle_frame
ctest --preset core-debug -R '^bundle_frame$' --no-tests=error
```

## Verify a frame offline

Pass the bounded frame bytes to [`mapp::evidence::verify_frame`](../libs/evidence/include/mapp/verify.hpp). The library uses only the supplied bytes and the built-in Lines v1 rules. It returns a report without retaining the inputs. A successful reproduction means that the entire stored result, including the explanation, matches the new calculation. The delivery example reproduces successfully even though its two sequences differ.

| What the recipient finds | Structure | Member digests | Reproduction |
| --- | --- | --- | --- |
| Original delivery frame | Valid | Match | Matches the stored difference |
| Missing sequence entry and payload | Missing input | Unchecked | Unchecked |
| Unknown profile or options with matching digests | Valid | Match | Unsupported profile |
| Changed text with its old digest | Valid | Mismatch | Unchecked |
| Wrong stored count with updated digests | Valid | Match | Disagreement |

Check `frame_error` first. An absent sequence has no inventory row. An empty sequence has a row and zero bytes. A truncated payload fails the size check. A newer bundle requires [read-only inspection](#inspect-newer-bundles). No rejected frame proceeds to digest checks.

For a valid v1 frame, `integrity` covers every member, including reviewed commentary. After all digests match, the verifier checks the exact profile and options before repeating the comparison. `reproduction` reports whether the saved result matches. `recomputed` contains the new outcome even if the stored result disagrees.

**Author identity remains unverified in every case.** The inventory travels with the contents. A matching digest helps detect accidental changes but cannot identify who supplied the frame. Use `explanation()` to show the finding and this limitation together.

Run the [offline verification tests](../tests/bundle_verify.cpp) against the public fixture.

```sh
cmake --preset core-debug
cmake --build --preset core-debug --target test_bundle_verify
ctest --preset core-debug -R '^bundle_verify$' --no-tests=error --output-on-failure
```

## Inspect newer bundles

The envelope version identifies how to locate the files. The manifest version identifies how to interpret them. For example, a fictional `mappbundle 2` manifest might add a `display-label` field while keeping the files in a familiar `mapp-frame 1` envelope. In that case a recipient can read the original text. The meaning of the new field and the stored conclusion remain unverified.

Use [`inspect_frame`](../libs/evidence/include/mapp/frame.hpp) for a read-only preview. Apply the same read limit as for [validation](#validate-before-display). The result determines which operations a reader can offer.

| Result | Available actions |
| --- | --- |
| `ValidatedFrame` | Read the v1 members and pass them to subsequent verification checks. |
| `NewerBundle` | Show `reason()` alongside the original members. Disable verification, recomputation and saving. The HTML preview includes the warning automatically. |
| `FrameError` | Explain the error without showing content. |

Inspection requires the v1 envelope, all its limits and the same ordered member roles and references. A newer manifest starts with a decimal version greater than one without leading zeroes. It may append unique fields after the commentary declaration. Each field uses a lowercase ASCII name containing letters, digits, hyphens or underscores, a space, a nonempty UTF-8 value without ASCII control characters, then LF. A repeated name or a change to an existing role stops inspection.

`NewerBundle::original_bytes()` retains every byte, including unknown fields. The preview has no conversion to a v1 input and no write operation. Strict `validate_frame` still rejects newer bundles, and neither reader accepts extra fields on v1.

The [frame test](../tests/bundle_frame.cpp) builds a synthetic v2 manifest, updates its inventory and checks that the preview retains the original frame after the caller releases its buffer. Run the same `bundle_frame` test as above.
