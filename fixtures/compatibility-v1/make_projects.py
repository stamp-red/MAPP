"""Rebuild logical project specimens into a NEW directory; never touch the library."""
import argparse
from pathlib import Path
import re
import sqlite3


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    output = parser.parse_args().output
    output.mkdir(exist_ok=False)
    recipe = Path(__file__).with_name("project-seed.sql").read_text(encoding="utf-8")
    stages = re.split(r"^-- v([0-9]+)$", recipe, flags=re.MULTILINE)
    history = ""
    for label, stage in zip(stages[1::2], stages[2::2]):
        history += stage
        with sqlite3.connect(output / f"v{label}.sqlite") as db:
            db.executescript("PRAGMA page_size=1024; PRAGMA foreign_keys=ON;" + history)
            db.execute(f"PRAGMA user_version={int(label)}")
        db.close()


if __name__ == "__main__":
    main()
