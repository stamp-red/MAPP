"""Verify the synthetic delivery-v1 contract independently of product code."""

import hashlib
import json
import unittest
from collections import Counter, defaultdict
from copy import deepcopy
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1] / "fixtures" / "delivery-v1"
CASES = [f"delivery-{i:02}" for i in range(1, 8)]
VARIANTS = {"missing-id.har", "missing-case.har", "duplicate-id.har", "removed-field.har"}


def options(row):
    return json.loads(row["response"]["content"]["text"])["options"]


class DeliveryContract(unittest.TestCase):
    def setUp(self):
        self.selection = json.loads((ROOT / "selection.json").read_bytes())
        self.expected = json.loads((ROOT / "expected.json").read_bytes())
        self.assertEqual(self.selection["profile"], "delivery-v1")
        self.assertEqual(self.expected["profile"], "delivery-v1")
        self.assertEqual(self.selection["scope"], "local synthetic fixtures only")
        self.assertEqual(self.selection["approved"], {
            "caseId": "entry._mappCaseId",
            "status": "entry.response.status",
            "options": "entry.response.content.text#/options",
        })
        self.assertEqual(self.selection["route"], "delivery-options")
        self.assertEqual(self.selection["method"], "GET")
        self.assertIs(self.selection["ordered"], True)
        self.assertIs(self.selection["caseSensitive"], True)
        self.assertEqual(self.selection["redactedBodyOrdinals"], {"removed-field.har": [3]})
        pins = self.selection["archiveSha256"]
        self.assertEqual(set(pins), VARIANTS | {"before.har", "after.har"})
        self.assertEqual(set(self.expected["againstBefore"]), VARIANTS | {"after.har"})
        self.assertEqual(sorted(self.expected["cases"]), CASES)

        self.rows = {}
        for name, pin in pins.items():
            raw = (ROOT / name).read_bytes()
            self.assertEqual(hashlib.sha256(raw).hexdigest(), pin, name)
            log = json.loads(raw)["log"]
            self.assertEqual(log["version"], "1.2")
            self.rows[name] = log["entries"]
            for row in self.rows[name]:
                self.assertEqual(row["request"]["method"], self.selection["method"])
                self.assertEqual(row["request"]["url"], "https://delivery.invalid/options")
                content = row["response"]["content"]
                self.assertEqual(content["mimeType"], "application/json")
                if "text" in content:
                    self.assertEqual(content["size"], len(content["text"].encode("utf-8")))

    def test_positions_and_values(self):
        for side in ("before", "after"):
            rows = self.rows[side + ".har"]
            self.assertEqual(sorted(row["_mappCaseId"] for row in rows), CASES)
            for position, row in enumerate(rows, start=1):
                expected = self.expected["cases"][row["_mappCaseId"]]
                self.assertEqual(position, expected[side])
                self.assertEqual(row["response"]["status"], expected["status"])
                values = expected["options"]
                if side == "after":
                    values = expected.get("afterOptions", values)
                self.assertEqual(options(row), values)
        self.assertNotEqual([r["_mappCaseId"] for r in self.rows["before.har"]],
                            [r["_mappCaseId"] for r in self.rows["after.har"]])

    def test_one_change_per_variant(self):
        for name in VARIANTS:
            with self.subTest(name=name):
                rows = deepcopy(self.rows["after.har"])
                if name == "missing-id.har":
                    del rows[5]["_mappCaseId"]
                elif name == "missing-case.har":
                    del rows[5]
                elif name == "duplicate-id.har":
                    rows.append(rows[0])
                else:
                    response = rows[2]["response"]
                    del response["content"]["text"]
                    response["content"]["size"] = 0
                    response["bodySize"] = -1
                self.assertEqual(self.rows[name], rows)

    def compare(self, name):
        right = self.rows[name]
        groups = defaultdict(list)
        unknown = []
        for ordinal, row in enumerate(right, start=1):
            if "_mappCaseId" in row:
                groups[row["_mappCaseId"]].append(ordinal)
            else:
                unknown.append(ordinal)
        self.assertTrue(set(groups).issubset(CASES))
        missing, duplicates, removed, reordered = [], {}, [], []
        statuses = lists = 0
        redacted = self.selection["redactedBodyOrdinals"].get(name, [])
        for left in self.rows["before.har"]:
            key = left["_mappCaseId"]
            positions = groups[key]
            if not positions:
                missing.append(key)
            elif len(positions) > 1:
                duplicates[key] = positions
            else:
                position = positions[0]
                row = right[position - 1]
                self.assertEqual(row["response"]["status"], left["response"]["status"])
                statuses += 1
                if position in redacted:
                    self.assertNotIn("text", row["response"]["content"])
                    removed.append(key)
                elif options(row) == options(left):
                    lists += 1
                else:
                    # A pure reorder preserves multiplicity, including repeated options.
                    self.assertEqual(Counter(options(row)), Counter(options(left)))
                    reordered.append(key)
        result = "different" if reordered else "agree"
        if unknown or missing or duplicates or removed:
            result = "incomplete"
        return dict(result=result, equalStatuses=statuses, equalLists=lists, reordered=reordered,
                    unidentified=unknown, missing=missing, duplicate=duplicates, removed=removed)

    def test_expected_answers(self):
        for name, expected in self.expected["againstBefore"].items():
            with self.subTest(name=name):
                actual = self.compare(name)
                self.assertEqual(actual, expected)
                self.assertEqual(actual["reordered"], ["delivery-07"])
                if name == "after.har":
                    self.assertEqual((actual["equalStatuses"], actual["equalLists"]), (7, 6))
                else:
                    self.assertEqual(actual["result"], "incomplete")


if __name__ == "__main__":
    unittest.main(verbosity=2)
