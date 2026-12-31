# Seven delivery cases

Compare [before.har](before.har) with [after.har](after.har) by case ID. These fictional HAR 1.2 files contain the same seven cases in different source orders. The status is 200 throughout. Six lists agree. For `delivery-07`, the first two options trade places. The overall result is **different**.

| Case | Before ordinal | After ordinal | Ordered options before | Ordered options after |
| --- | ---: | ---: | --- | --- |
| delivery-01 | 1 | 5 | standard | standard |
| delivery-02 | 2 | 3 | express, pickup | express, pickup |
| delivery-03 | 3 | 6 | pickup | pickup |
| delivery-04 | 4 | 1 | standard, weekend | standard, weekend |
| delivery-05 | 5 | 7 | courier, pickup, weekend | courier, pickup, weekend |
| delivery-06 | 6 | 4 | standard, standard, express | standard, standard, express |
| delivery-07 | 7 | 2 | standard, express, pickup | express, standard, pickup |

## Local review and field selection

[selection.json](selection.json) defines the `delivery-v1` exercise. Its local approval applies only to the six files with the listed SHA-256 digests. Check the original bytes with LF line endings before reading any field. For these examples, accept GET with the local label `delivery-options`. Approve the entry extension `_mappCaseId` for correspondence and require both the response status and the ordered `options` array inside the JSON response text. Compare strings exactly, preserving case, repeats and order. The missing text at ordinal 3 of `removed-field.har` was deliberately redacted.

The archive cannot grant itself approval. Keep the one-based ordinal on each side alongside the case ID. Match only a unique ID on both sides, irrespective of timestamp, URL or position. All URLs are inert. This exercise leaves the default [review-v1 policy](../../docs/har-v1.md) unchanged. The [optional case ID review](../../docs/har-v1.md#approved-case-ids) retains these IDs in a project. Run the [saved case pairing test](../../docs/project.md#pairing-saved-cases) to check the source positions and conflicts after reopening.

## Incomplete cases

Use each file separately in place of `after.har`. Each result is **incomplete** and still reports the known reorder of `delivery-07`.

| Replacement | Unresolved evidence | Equal statuses | Equal lists |
| --- | --- | ---: | ---: |
| [missing-id.har](missing-id.har) | Ordinal 6 has no ID. Leave `delivery-03` unmatched. | 6 | 5 |
| [missing-case.har](missing-case.har) | The archive omits `delivery-03`. Six rows remain. | 6 | 5 |
| [duplicate-id.har](duplicate-id.har) | Both ordinals 1 and 8 claim `delivery-04`. Select neither. | 6 | 5 |
| [removed-field.har](removed-field.har) | The status for `delivery-02` remains. Its required list was removed. | 7 | 5 |

## Reproduce the checks

From the repository root, run `python tests/delivery-contract.py` with Python 3.9 or later, or run `ctest --preset core-debug -R '^delivery_contract$' -V` after the headless build.

[expected.json](expected.json) records the reviewed source positions and answers independently of the product. The [fixture test](../../tests/delivery-contract.py) verifies the approved inputs, checks each variant against the single intended change, and recomputes all five comparisons. It uses only the Python standard library.

To inspect the changed case manually, use a fresh database and the positions from the table. These commands approve only the selected rows for local import. The CLI compares their status and exact saved text.

```sh
mapp import fixtures/delivery-v1/before.har --policy review-v1 --project cases.db --approve 7 GET delivery-options approve
mapp import fixtures/delivery-v1/after.har --policy review-v1 --project cases.db --approve 2 GET delivery-options approve
mapp compare-saved cases.db 1 7 2 2
```

Expect `status agree | body different | overall different` and exit 1. The fixture test also checks that the two lists have exactly the same members and multiplicities.

## Equivalent exporter layouts

[interop-with-pages.har](interop-with-pages.har) contains the same seven observations
in the same source order as `before.har`, with optional page references, vendor fields
and reordered JSON object members. It is a separate `review-v1` importer regression,
not another archive approved by `selection.json`. See the
[exporter layout test](../../docs/har-v1.md#exporter-layouts).
