# Selected observations v1

Use [`export_observations`](../libs/evidence/include/mapp/observations.hpp) to get the ordered text lines from **one approved pair** as UTF-8 JSON or CSV. Choose `ObservationFormat::json` or `ObservationFormat::csv` and supply the current selection and its approved [reproducible export](bundle-v1.md#choose-an-export-mode). The function reads only the approved frame's two text members. Missing approval, a stale selection, an omitted input or a summary yields no document. The caller owns the returned bytes and any file write.

Both copies contain all the selected text. They omit project metadata, other records, commentary (even when reviewed) and the comparison result. Use the original bundle to check a recorded conclusion. Review the exact output before sharing it with the intended recipient.

## JSON

Keep the [observation schema](../schemas/observations-v1.schema.json) beside the [Lines v1 schema](../schemas/lines-result-v1.schema.json) for offline validation. This example contains two identical line values on the left and a present, empty right input.

```json
{
  "version": 1,
  "profile": "lines-v1",
  "scope": "selected-pair",
  "omitted": ["project-metadata", "other-records", "commentary", "result"],
  "left": [
    {"ordinal": 1, "begin": 0, "end": 3, "ending": "lf", "text": "001"},
    {"ordinal": 2, "begin": 4, "end": 7, "ending": "none", "text": "001"}
  ],
  "right": []
}
```

Check the version, profile, scope and omissions against the example. Read each array in order. Each side has at most 256 occurrences and 4,096 bytes including terminators. Preserve `text` as a string, including leading zeroes, quotes and control characters. Keep repeated values separate by side and one-based integer `ordinal`. Check the integer UTF-8 byte range `[begin,end)` and append the `lf`, `crlf` or `none` terminator following the [Lines v1 rules](lines-v1.md#from-bytes-to-lines).

## CSV

Use a UTF-8 comma-delimited reader with double quotes, doubled embedded quotes and CRLF record endings. This is the same selection.

```csv
version,profile,scope,omitted,conversion,side,count,ordinal,begin,end,ending,text
1,lines-v1,selected-pair,project-metadata|other-records|commentary|result,numbers-as-text|json-string,left,2,1,0,3,lf,"json:""001"""
1,lines-v1,selected-pair,project-metadata|other-records|commentary|result,numbers-as-text|json-string,left,2,2,4,7,none,"json:""001"""
1,lines-v1,selected-pair,project-metadata|other-records|commentary|result,numbers-as-text|json-string,right,0,,,,,
```

CSV loses native types and array structure. Each row repeats the scope, omissions and conversion rule. Import cells as text to avoid automatic type inference.

1. Require the exact header and the first five values shown above. The vertical bar separates omission and conversion labels.
2. Read `left` then `right`. Convert `version`, `count`, `ordinal`, `begin` and `end` from unsigned decimal text. Check the occurrence count for each side. A zero count occupies one row with five blank trailing cells. A single empty line has count one and an encoded empty string.
3. After CSV decoding, strip the literal `json:` prefix from the text cell and parse the remainder as a JSON string. This preserves lone CR and NUL and keeps formula-like values behind a fixed alphabetic prefix. Treat decoded values as data even when they start with `=`. Check line order, ranges and terminators as for JSON.

## Reimport the synthetic fixtures

The [independent Python reader](../tests/bundle_observations.py) uses standard JSON and CSV parsers, checks field types and reconstructs the original sequences. The [C++ test](../tests/bundle_observations.cpp) checks hidden metadata, commentary and approval changes.

```sh
cmake --preset core-debug
cmake --build --preset core-debug --target test_bundle_observations
ctest --preset core-debug -R '^bundle_observations$' --no-tests=error --output-on-failure
```
