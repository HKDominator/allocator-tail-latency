#!/usr/bin/env python3
"""The Markdown subset the chapters are written in, and a parser for it.

Shared by the two renderers -- ``build_document.py`` for .docx and
``build_latex.py`` for the acmart manuscript -- so that a construct accepted by
one is accepted by the other, and so that a chapter cannot render correctly in
one output and silently wrongly in the other.

The dialect is deliberately small: headings, paragraphs, bullet and numbered
lists, tables, fenced code, images, and inline bold, italic and code. The
parser hands each construct to a builder object; the builders decide what the
construct becomes. Anything outside the dialect is passed through as paragraph
text rather than dropped, which is the failure mode that matters here -- a
table quietly missing from a submitted document is not noticed until after it
is marked.
"""

from __future__ import annotations

import re
from pathlib import Path


INLINE = re.compile(
    r"(\*\*.+?\*\*)"      # bold
    r"|(`[^`]+`)"          # inline code
    r"|(\*[^*]+\*)"        # italic
)


def inline_parts(text: str):
    """Split inline markup into (kind, text) pairs.

    kind is one of "bold", "code", "italic" or "plain". Each builder decides
    what those become; the split itself is shared so that the two renderers
    cannot disagree about where the markup is.
    """
    for part in INLINE.split(text):
        if not part:
            continue
        if part.startswith("**") and part.endswith("**"):
            yield "bold", part[2:-2]
        elif part.startswith("`") and part.endswith("`"):
            yield "code", part[1:-1]
        elif part.startswith("*") and part.endswith("*") and len(part) > 2:
            yield "italic", part[1:-1]
        else:
            yield "plain", part


# ------------------------------------------------------------------- blocks

def split_table_row(line: str) -> list[str]:
    return [cell.strip() for cell in line.strip().strip("|").split("|")]


def is_table_separator(line: str) -> bool:
    return bool(re.fullmatch(r"\|[\s:|-]+\|", line.strip()))


def render(markdown: str, builder, source: Path) -> None:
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
