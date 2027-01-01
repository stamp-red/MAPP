"""Check the C++ structural tests and parse the emitted sample as HTML."""

import subprocess
import sys
from html.parser import HTMLParser


class Preview(HTMLParser):
    def __init__(self):
        super().__init__()
        self.events = []
        self.text = ""

    def handle_starttag(self, tag, attrs):
        self.events.append((tag, attrs))

    def handle_endtag(self, tag):
        self.events.append(("/" + tag, []))

    def handle_data(self, data):
        self.text += data


result = subprocess.run([sys.argv[1]], check=True, stdout=subprocess.PIPE, timeout=30)
preview = Preview()
preview.feed(result.stdout.decode("utf-8").replace("\r\n", "\n"))
preview.close()
if preview.events != [("pre", []), ("code", []), ("/code", []), ("/pre", [])]:
    raise AssertionError(f"Unexpected markup in preview: {preview.events}")
if preview.text != '\n</code></pre><b>café &amp; tea</b>\r\n<folder name="A&B">\\x00':
    raise AssertionError(f"Expected literal text, got {preview.text!r}")
