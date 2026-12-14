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

sys.path.insert(0, str(Path(__file__).resolve().parent))
from mdparse import inline_parts, render  # noqa: E402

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

def add_inline(paragraph, text: str) -> None:
    """Render bold, italic and inline code into an existing paragraph."""
    for kind, part in inline_parts(text):
        if kind == "bold":
            paragraph.add_run(part).bold = True
        elif kind == "code":
            run = paragraph.add_run(part)
            run.font.name = "Consolas"
            run.font.size = Pt(9.5)
        elif kind == "italic":
            paragraph.add_run(part).italic = True
        else:
            paragraph.add_run(part)


# ------------------------------------------------------------------- blocks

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


def build(chapters: list[Path], out_path: Path,
          title: str = TITLE, subtitle: str = SUBTITLE,
          classification: str = CLASSIFICATION,
          title_page: bool = True) -> None:
    doc = Document()

    style = doc.styles["Normal"]
    style.font.name = "Calibri"
    style.font.size = Pt(11)

    # Title block, matching the Lab3-4 submission. Suppressed with
    # --no-title-page for the journal manuscript, whose own front matter
    # chapter carries the title, author, abstract and classification in the
    # order the target venue's template wants them.
    if title_page:
        para = doc.add_paragraph()
        para.alignment = WD_ALIGN_PARAGRAPH.CENTER
        run = para.add_run(title)
        run.bold = True
        run.font.size = Pt(18)

        para = doc.add_paragraph()
        para.alignment = WD_ALIGN_PARAGRAPH.CENTER
        run = para.add_run(subtitle)
        run.font.size = Pt(14)

        meta = doc.add_paragraph()
        meta.alignment = WD_ALIGN_PARAGRAPH.CENTER
        run = meta.add_run(f"{classification}\nAuthor: {AUTHOR}")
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
    parser.add_argument("--title", default=TITLE)
    parser.add_argument("--subtitle", default=SUBTITLE)
    parser.add_argument("--classification", default=CLASSIFICATION)
    parser.add_argument("--no-title-page", action="store_true",
                        help="omit the generated title block, for a document "
                             "whose first chapter is its own front matter")
    args = parser.parse_args()

    docs_dir = Path(args.docs) if args.docs else Path(__file__).resolve().parents[1] / "docs"
    names = args.chapters or DEFAULT_CHAPTERS
    chapters = [docs_dir / n for n in names]

    build(chapters, Path(args.out), title=args.title,
          subtitle=args.subtitle, classification=args.classification,
          title_page=not args.no_title_page)
    return 0


if __name__ == "__main__":
    sys.exit(main())
