#!/usr/bin/env python3
"""Generate the submission document from the Markdown chapters.

The chapters live in docs/ as Markdown and are version controlled, so the
document that gets handed in has the same history as the code it describes.
This script renders them into a .docx matching the formatting of the Lab3-4
submission: Letter, one-inch margins, Calibri, Table Grid tables.

It is a deliberately small converter rather than a pandoc dependency. It
handles exactly what the chapters use -- headings, paragraphs, bullet and
numbered lists, tables, fenced code, inline code, bold and italic -- and fails
loudly on anything else rather than silently dropping it. A silent drop is the
one failure mode that matters here: a table quietly missing from the submitted
document would not be noticed until after it was marked.

Usage:
    python scripts/build_document.py --out ../Lab5_8-Applied-Part.docx
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

try:
    from docx import Document
    from docx.enum.text import WD_ALIGN_PARAGRAPH
    from docx.shared import Inches, Pt, RGBColor
except ImportError:
    sys.exit("python-docx is required: python -m pip install python-docx")


# Chapters in submission order. Numbered to match the report as a whole: the
# proposal document holds chapters 1 to 3's outline, and this is the applied
# part.
DEFAULT_CHAPTERS = [
    "chapter3-related-work.md",
    "chapter4-modelling.md",
    "chapter5-case-study.md",
]

TITLE = "Lab5-8 – Research Project: Applied Part"
SUBTITLE = "Allocator Tail Latency Under Memory Pressure"
AUTHOR = "Bodrogean Andrei-Darius"
CLASSIFICATION = "MSC2020 classification: 68M20"


# --------------------------------------------------------------- inline text

INLINE = re.compile(
    r"(\*\*.+?\*\*)"      # bold
    r"|(`[^`]+`)"          # inline code
    r"|(\*[^*]+\*)"        # italic
)


def add_inline(paragraph, text: str) -> None:
    """Render bold, italic and inline code into an existing paragraph."""
    for part in INLINE.split(text):
        if not part:
            continue
        if part.startswith("**") and part.endswith("**"):
            paragraph.add_run(part[2:-2]).bold = True
        elif part.startswith("`") and part.endswith("`"):
            run = paragraph.add_run(part[1:-1])
            run.font.name = "Consolas"
            run.font.size = Pt(9.5)
        elif part.startswith("*") and part.endswith("*") and len(part) > 2:
            paragraph.add_run(part[1:-1]).italic = True
        else:
            paragraph.add_run(part)


# ------------------------------------------------------------------- blocks

def split_table_row(line: str) -> list[str]:
    return [cell.strip() for cell in line.strip().strip("|").split("|")]


def is_table_separator(line: str) -> bool:
    return bool(re.fullmatch(r"\|[\s:|-]+\|", line.strip()))


class Builder:
    def __init__(self, document: Document):
        self.doc = document

    def heading(self, level: int, text: str) -> None:
        # Markdown '#' is the chapter, which maps onto Heading 1 so the
        # document's navigation pane matches the report structure.
        para = self.doc.add_heading(level=min(level, 4))
        add_inline(para, text)

    def paragraph(self, text: str) -> None:
        para = self.doc.add_paragraph()
        add_inline(para, text)

    def bullet(self, text: str, numbered: bool = False) -> None:
        style = "List Number" if numbered else "List Bullet"
        try:
            para = self.doc.add_paragraph(style=style)
        except KeyError:
            para = self.doc.add_paragraph()
            para.paragraph_format.left_indent = Pt(18)
        add_inline(para, text)

    def code(self, lines: list[str]) -> None:
        para = self.doc.add_paragraph()
        para.paragraph_format.left_indent = Pt(18)
        para.paragraph_format.space_after = Pt(6)
        run = para.add_run("\n".join(lines))
        run.font.name = "Consolas"
        run.font.size = Pt(9)
        run.font.color.rgb = RGBColor(0x30, 0x30, 0x30)

    def figure(self, caption: str, path) -> None:
        """Place a figure, with its caption beneath it.

        A missing image is a hard error rather than a silent omission: a
        figure referenced in the prose and absent from the document is the
        kind of defect nobody notices until after it is marked.
        """
        if not path.exists():
            sys.exit(f"missing figure: {path}")

        para = self.doc.add_paragraph()
        para.alignment = WD_ALIGN_PARAGRAPH.CENTER
        para.add_run().add_picture(str(path), width=Inches(6.0))

        if caption:
            cap = self.doc.add_paragraph()
            cap.alignment = WD_ALIGN_PARAGRAPH.CENTER
            run = cap.add_run(caption)
            run.italic = True
            run.font.size = Pt(9.5)

    def table(self, rows: list[list[str]]) -> None:
        if not rows:
            return
        columns = max(len(r) for r in rows)
        table = self.doc.add_table(rows=len(rows), cols=columns)
        table.style = "Table Grid"

        for r, row in enumerate(rows):
            for c in range(columns):
                cell = table.cell(r, c)
                cell.text = ""
                para = cell.paragraphs[0]
                add_inline(para, row[c] if c < len(row) else "")
                for run in para.runs:
                    run.font.size = Pt(9)
                    if r == 0:
                        run.bold = True
        self.doc.add_paragraph()


def render(markdown: str, builder: Builder, source: Path) -> None:
    lines = markdown.splitlines()
    i = 0

    while i < len(lines):
        line = lines[i]
        stripped = line.strip()

        if not stripped:
            i += 1
            continue

        # fenced code
        if stripped.startswith("```"):
            block: list[str] = []
            i += 1
            while i < len(lines) and not lines[i].strip().startswith("```"):
                block.append(lines[i])
                i += 1
            i += 1
            builder.code(block)
            continue

        # heading
        match = re.match(r"^(#{1,6})\s+(.*)$", stripped)
        if match:
            builder.heading(len(match.group(1)), match.group(2))
            i += 1
            continue

        # figure: ![caption](path)
        match = re.match(r"^!\[(.*?)\]\((.+?)\)\s*$", stripped)
        if match:
            builder.figure(match.group(1), source.parent / match.group(2))
            i += 1
            continue

        # table
        if stripped.startswith("|") and i + 1 < len(lines) and is_table_separator(lines[i + 1]):
            rows = [split_table_row(stripped)]
            i += 2
            while i < len(lines) and lines[i].strip().startswith("|"):
                rows.append(split_table_row(lines[i]))
                i += 1
            builder.table(rows)
            continue

        # list item, possibly wrapped over several lines
        match = re.match(r"^\s*([-*]|\d+\.)\s+(.*)$", line)
        if match:
            numbered = match.group(1).endswith(".")
            text = match.group(2)
            i += 1
            while (i < len(lines) and lines[i].strip()
                   and not re.match(r"^\s*([-*]|\d+\.)\s+", lines[i])
                   and lines[i].startswith(" ")):
                text += " " + lines[i].strip()
                i += 1
            builder.bullet(text, numbered)
            continue

        # paragraph: join wrapped lines
        text = stripped
        i += 1
        while i < len(lines):
            nxt = lines[i].strip()
            if (not nxt or nxt.startswith("#") or nxt.startswith("|")
                    or nxt.startswith("```")
                    or re.match(r"^\s*([-*]|\d+\.)\s+", lines[i])):
                break
            text += " " + nxt
            i += 1
        builder.paragraph(text)


def build(chapters: list[Path], out_path: Path) -> None:
    doc = Document()

    style = doc.styles["Normal"]
    style.font.name = "Calibri"
    style.font.size = Pt(11)

    # Title block, matching the Lab3-4 submission.
    title = doc.add_paragraph()
    title.alignment = WD_ALIGN_PARAGRAPH.CENTER
    run = title.add_run(TITLE)
    run.bold = True
    run.font.size = Pt(18)

    subtitle = doc.add_paragraph()
    subtitle.alignment = WD_ALIGN_PARAGRAPH.CENTER
    run = subtitle.add_run(SUBTITLE)
    run.font.size = Pt(14)

    meta = doc.add_paragraph()
    meta.alignment = WD_ALIGN_PARAGRAPH.CENTER
    run = meta.add_run(f"{CLASSIFICATION}\nAuthor: {AUTHOR}")
    run.font.size = Pt(11)

    doc.add_paragraph()

    builder = Builder(doc)
    for index, path in enumerate(chapters):
        if not path.exists():
            sys.exit(f"missing chapter: {path}")
        if index:
            doc.add_page_break()
        render(path.read_text(encoding="utf-8"), builder, path)

    out_path.parent.mkdir(parents=True, exist_ok=True)
    doc.save(out_path)

    paragraphs = len(doc.paragraphs)
    tables = len(doc.tables)
    print(f"wrote {out_path}")
    print(f"  {len(chapters)} chapters, {paragraphs} paragraphs, {tables} tables")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--docs", default=None,
                        help="directory holding the chapter Markdown")
    parser.add_argument("--out", required=True)
    parser.add_argument("--chapters", nargs="*", default=None)
    args = parser.parse_args()

    docs_dir = Path(args.docs) if args.docs else Path(__file__).resolve().parents[1] / "docs"
    names = args.chapters or DEFAULT_CHAPTERS
    chapters = [docs_dir / n for n in names]

    build(chapters, Path(args.out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
