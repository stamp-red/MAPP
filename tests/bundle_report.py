"""Check the keyboard targets and literal contents of complete offline reports."""

import re
import subprocess
import sys
from html.parser import HTMLParser


class ReadingView(HTMLParser):
    def __init__(self):
        super().__init__()
        self.headings = []
        self.links = []
        self.css = ""
        self.policy = ""
        self.blocks = []
        self.paragraphs = []
        self.tables = []
        self.captions = []
        self.plain = ""
        self.current = ""

    def handle_starttag(self, tag, attrs):
        if tag == "code" and self.current == "td":
            assert not attrs
            return
        self.current = tag
        values = dict(attrs)
        assert len(values) == len(attrs)
        if tag == "html":
            assert values == {"lang": "en"}
        elif tag == "meta":
            if "http-equiv" in values:
                assert values["http-equiv"] == "Content-Security-Policy"
                self.policy = values["content"]
            else:
                assert values == {"charset": "utf-8"} or values.get("name") == "viewport"
        elif tag in ("h1", "h2"):
            assert tag == ("h2" if self.headings else "h1")
            assert values == {"id": values["id"], "tabindex": "-1"}
            self.headings.append("#" + values["id"])
        elif tag == "a":
            assert values == {"href": values["href"]}
            self.links.append(values["href"])
        elif tag == "nav":
            assert values == {"aria-label": "Report sections"}
        elif tag == "table":
            assert not attrs
            self.tables.append([])
        elif tag == "caption":
            assert not attrs
            self.captions.append("")
        elif tag == "tr":
            assert not attrs
            self.tables[-1].append([])
        elif tag in ("td", "th"):
            row = self.tables[-1][-1]
            header = len(self.tables[-1]) == 1
            if header or not row:
                assert tag == "th" and values == {"scope": "col" if header else "row"}
            else:
                assert tag == "td" and not attrs
            row.append("")
        elif tag == "p":
            assert not attrs or values == {"class": "answer"}
            self.paragraphs.append("")
        else:
            assert tag in ("head", "title", "style", "body", "main", "section", "pre",
                           "code", "footer", "thead", "tbody"), tag
            assert not attrs
            if tag == "code":
                self.blocks.append("")

    def handle_endtag(self, tag):
        self.current = ""

    def handle_data(self, data):
        if self.current == "style":
            self.css += data
        elif self.current == "p":
            self.paragraphs[-1] += data
        elif self.current == "caption":
            self.captions[-1] += data
        elif self.current in ("td", "th"):
            self.tables[-1][-1][-1] += data
        elif self.current == "code":
            self.blocks[-1] += data


def sample(name, *sections):
    output = subprocess.check_output([sys.argv[1], name], timeout=30)
    text = output.decode("utf-8").replace("\r\n", "\n")
    plain = subprocess.check_output([sys.argv[1], name, "text"], timeout=30)
    plain = plain.decode("utf-8").replace("\r\n", "\n")
    assert text.startswith("<!doctype html>") and plain.startswith("Do the ordered lines agree?")
    assert "PRIVATE_NOTE" not in text + plain
    if name in ("summary", "redacted", "neither", "note"):
        assert not any(word in text + plain for word in ("Shipping", "Express", "Pickup", "Confirmed"))
    if name in ("redacted", "neither", "note"):
        assert not any(word in text + plain for word in ("different", "differ.", "retained", "insertions"))
    if name.startswith("unicode-") and name.endswith("-summary"):
        assert "source: " not in text + plain
    report = ReadingView()
    report.feed(text)
    report.close()
    assert report.policy == (
        "default-src 'none'; style-src 'unsafe-inline'; base-uri 'none'; form-action 'none'"
    )
    assert not re.search(r"url\s*\(|@import|image-set\s*\(", report.css, re.I)
    assert ":focus" in report.css and "pre-wrap" in report.css
    assert report.headings == ["#question", "#result", *sections]
    assert report.links == ["#result", *sections, "#question"]
    assert report.paragraphs[-1].startswith("MAPP · Lines v1")
    assert "@page" in report.css and "counter(page)" in report.css
    printing = report.css.split("@media print")[1]
    assert "nav, footer a { display: none }" in printing
    assert "thead { display: table-header-group }" in printing
    assert "break-inside: avoid" in printing
    assert printing.count("display: none") == 1
    tail = plain
    for paragraph in report.paragraphs:
        _, found, tail = tail.partition(paragraph)
        assert found
    assert report.blocks[0] in plain and plain.endswith(report.paragraphs[-1] + "\n")
    if name in ("summary", "redacted", "neither", "note") or name.endswith("-summary"):
        assert not report.tables and "approved Lines v1 summary" in plain
    else:
        assert "result.txt, left.txt and right.txt" in plain
    report.plain = plain
    return report


different = (
    "completion exact\nconclusion different\nleft 3\nright 3\n"
    "retained 2\ndeletions 1\ninsertions 1\nThe ordered line values differ.\n"
)
delivery = sample("delivery", "#left", "#right", "#commentary")
assert delivery.paragraphs[0] == "No. The ordered line values differ."
assert delivery.blocks == [different, "Only the delivery option changed."]
assert delivery.plain.endswith(
    "Reviewed commentary\n| Only the delivery option changed.\n\n" + delivery.paragraphs[-1] + "\n"
)
assert delivery.captions == ["left.txt · Lines v1", "right.txt · Lines v1"]
for table, side, option in zip(delivery.tables, ("left", "right"), ("Express", "Pickup")):
    assert table == [
        [f"{side}.txt line", "Text", "Ending"],
        ["1", "Shipping", "LF"], ["2", option, "LF"], ["3", "Confirmed", "None"],
    ]

summary = sample("summary")
assert summary.paragraphs[0] == delivery.paragraphs[0]
assert summary.blocks == [different]
assert summary.paragraphs[1] == (
    "Independent recomputation is unavailable. This summary excludes both sequences."
)
assert summary.paragraphs[2] == "No commentary is included."

unknown = "completion incomplete\nconclusion unknown\n"
for name, missing in (
    ("redacted", "The approved right sequence is missing."),
    ("neither", "Both approved sequences are missing."),
    ("note", "The approved left sequence is missing."),
):
    view = sample(name, "#commentary") if name == "note" else sample(name)
    assert view.paragraphs[0] == "Unknown. The comparison is incomplete."
    assert view.paragraphs[1] == (
        f"Only a summary is available. {missing}\n"
        "Independent recomputation requires both complete sequences."
    )
    assert view.paragraphs[2] == "This summary excludes both sequences."
    expected = [unknown]
    if name == "note":
        assert "| completion exact\n| conclusion agree\n| Reviewed commentary\n" in view.plain
        expected.append("completion exact\nconclusion agree\nReviewed commentary\n<a href='x'>A&B</a>")
    assert view.blocks == expected

empty = sample("empty", "#left", "#right")
assert empty.paragraphs[0] == "Yes. The ordered line values agree."
assert empty.paragraphs.count("Empty sequence (0 bytes).") == 2
assert empty.blocks[0].startswith("completion exact\nconclusion agree\n")

literal = sample("literal", "#left", "#right", "#commentary")
assert literal.tables[0][1:] == [
    ["1", "", "LF"], ["2", "</code></pre><img src='https://invalid.example/x'>", "CRLF"],
    ["3", "&\\x00", "None"],
]
assert literal.tables[1][1:] == [["1", r"<b>café</b> &amp;\\\x0d\x09", "None"]]
assert r"right.txt line 1 [None]  <b>café</b> &amp;\\\x0d\x09" in literal.plain
assert literal.blocks[1:] == ["</style><script>alert(1)</script>"]
assert "left.txt line 3 [None]  &\\x00" in literal.plain
assert "| </style><script>alert(1)</script>" in literal.plain
assert "\x00" not in literal.plain

long = sample("long", "#left", "#right")
assert long.captions == delivery.captions and len(long.tables) == 2
expected = []
for table, side, prefix, ending in zip(
    long.tables, ("left", "right"), ("Before", "After"), ("CRLF", "LF")
):
    assert len(table) == 257
    for i, row in enumerate(table[1:], 1):
        assert row == [str(i), f"{prefix}-{i}", ending]
        expected.append(f"{side}.txt line {i} [{ending}]  {prefix}-{i}")
assert [s for s in long.plain.splitlines() if ".txt line " in s] == expected


for code in ("0085", "2028", "2029"):
    separator = chr(int(code, 16))
    displayed = rf"café\u{code}東京 \\u{code}"
    for summary_only in (False, True):
        name = "unicode-" + code + ("-summary" if summary_only else "")
        sections = ("#commentary",) if summary_only else ("#left", "#right", "#commentary")
        view = sample(name, *sections)
        lines = view.plain.splitlines()
        assert separator not in view.plain, f"{name}: raw U+{code} in plain text"
        commentary = lines.index("Reviewed commentary")
        assert lines[commentary + 1:commentary + 5] == [
            "| first", "| note: " + displayed, "| last", "",
        ]
        assert view.blocks[1:] == ["first\nnote: " + displayed + "\nlast"]
        if not summary_only:
            expected = "source: " + displayed
            assert [line for line in lines if ".txt line " in line] == [
                "left.txt line 1 [None]  " + expected
            ]
            assert view.tables == [[["left.txt line", "Text", "Ending"], ["1", expected, "None"]]]
