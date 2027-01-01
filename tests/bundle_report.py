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
        self.current = ""

    def handle_starttag(self, tag, attrs):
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
        elif tag == "p":
            assert not attrs or values == {"class": "answer"}
            self.paragraphs.append("")
        else:
            assert tag in ("head", "title", "style", "body", "main", "pre", "code", "footer"), tag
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
        elif self.current == "code":
            self.blocks[-1] += data


def sample(name, *sections):
    output = subprocess.check_output([sys.argv[1], name], timeout=30)
    text = output.decode("utf-8").replace("\r\n", "\n")
    assert text.startswith("<!doctype html>") and "PRIVATE_NOTE" not in text
    if name in ("summary", "redacted", "neither", "note"):
        assert not any(word in text for word in ("Shipping", "Express", "Pickup", "Confirmed"))
    if name in ("redacted", "neither", "note"):
        assert not any(word in text for word in ("different", "differ.", "retained", "insertions"))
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
    return report


different = (
    "completion exact\nconclusion different\nleft 3\nright 3\n"
    "retained 2\ndeletions 1\ninsertions 1\nThe ordered line values differ.\n"
)
delivery = sample("delivery", "#left", "#right", "#commentary")
assert delivery.paragraphs[0] == "No. The ordered line values differ."
assert delivery.blocks == [
    different,
    "Shipping\nExpress\nConfirmed",
    "Shipping\nPickup\nConfirmed",
    "Only the delivery option changed.",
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
        expected.append("completion exact\nconclusion agree\nReviewed commentary\n<a href='x'>A&B</a>")
    assert view.blocks == expected

empty = sample("empty", "#left", "#right")
assert empty.paragraphs[0] == "Yes. The ordered line values agree."
assert empty.paragraphs.count("Empty sequence (0 bytes).") == 2
assert empty.blocks[0].startswith("completion exact\nconclusion agree\n")

literal = sample("literal", "#left", "#right", "#commentary")
assert literal.blocks[1:] == [
    "\n</code></pre><img src='https://invalid.example/x'>\r\n&\\x00",
    "<b>café</b> &amp;",
    "</style><script>alert(1)</script>",
]
