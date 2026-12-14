#!/usr/bin/env python3
"""Render the chapters into an acmart manuscript and compile it to PDF.

The target venue is ACM TOMPECS (see docs/venue.md), so the manuscript uses the
``acmart`` class in the ``acmsmall`` journal style with the ``manuscript``
option, which is the single-column review format ACM asks for. The reference
list is produced by ``ACM-Reference-Format.bst`` from docs/references.bib, so
the ACM Reference Format comes out of ACM's own style file rather than out of my
formatting.

The chapters are the same Markdown the .docx build uses, parsed by the same
module, so the two outputs cannot diverge in content. What differs is only what
each construct becomes.

Front matter is not a chapter. docs/frontmatter.md is read for the title,
abstract, CCS concepts and keywords, and emitted through the class's own
commands; that also keeps chapters 1 to 6 numbered as sections 1 to 6, which is
what every cross-reference in the prose assumes.

Usage:
    python3 scripts/build_latex.py --out build/paper
"""

from __future__ import annotations

import argparse
import re
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from mdparse import inline_parts, render  # noqa: E402


# --------------------------------------------------------------- characters

#: Characters the chapters use that T1-encoded pdfTeX will not take verbatim.
#: Each is mapped rather than stripped; a silently dropped multiplication sign
#: would turn "63.6x" into "63.6", which is the kind of error that survives
#: proofreading.
UNICODE = {
    "µ": r"$\mu$",            # micro sign, as in mu = 0.90
    "§": r"\S",               # section sign
    "—": "---",               # em dash
    "–": "--",                # en dash
    "×": r"$\times$",
    "÷": r"$\div$",
    "−": "$-$",               # true minus
    "→": r"$\rightarrow$",
    "≥": r"$\ge$",
    "≤": r"$\le$",
    "·": r"\textperiodcentered{}",
    "é": r"\'{e}",
    "ș": r"\c{s}",            # s-comma, as in Babes-Bolyai
}

ESCAPE = {
    "\\": r"\textbackslash{}",
    "&": r"\&",
    "%": r"\%",
    "$": r"\$",
    "#": r"\#",
    "_": r"\_",
    "{": r"\{",
    "}": r"\}",
    "~": r"\textasciitilde{}",
    "^": r"\textasciicircum{}",
}


def escape(text: str) -> str:
    """Escape LaTeX specials, then map the non-ASCII characters in use."""
    out = []
    for ch in text:
        if ch in ESCAPE:
            out.append(ESCAPE[ch])
        else:
            out.append(ch)
    s = "".join(out)
    for ch, repl in UNICODE.items():
        s = s.replace(ch, repl)
    return s


#: The chapters cite by number, because they are also read as Markdown and as
#: a .docx where there is no \cite. The numbers are the alphabetical positions
#: in docs/references.md, and this maps them onto the keys in references.bib so
#: that the manuscript cites properly and BibTeX, not the prose, decides how the
#: list is formatted. A number with no entry here would be left as literal text
#: and would show up as an uncited reference, so the mapping is asserted
#: complete against the .bib at build time.
CITATION_KEYS = {
    1: "barroso2017microseconds",
    2: "berger2000hoard",
    3: "berger2002reconsidering",
    4: "dean2013tail",
    5: "evans2006jemalloc",
    6: "fsf-glibc-tunables",
    7: "google-tcmalloc",
    8: "gorman2004linuxvm",
    9: "hunter2021fleet",
    10: "johnstone1998fragmentation",
    11: "lagarcavilla2019farmemory",
    12: "leijen2019mimalloc",
    13: "li2014tales",
    14: "lietar2019snmalloc",
    15: "linux-cgroup-v2",
    16: "linux-psi",
    17: "maas2021subrelease",
    18: "mytkowicz2009wrongdata",
    19: "pi2021memoryservice",
    20: "powers2019mesh",
    21: "robson1971store",
    22: "tene-hdrhistogram",
    23: "vankempen2026reconsidering",
    24: "weiner2022tmo",
    25: "wilson1995survey",
}

CITATION = re.compile(r"\[(\d{1,2})\]")


def cite(escaped: str) -> str:
    """Turn [12] into \cite{key}, leaving anything unmapped alone.

    Applied after escaping, which leaves square brackets untouched. Markers
    inside inline code are not converted, because inline code is a literal.
    """
    def repl(match):
        key = CITATION_KEYS.get(int(match.group(1)))
        return r"\cite{%s}" % key if key else match.group(0)
    return CITATION.sub(repl, escaped)


#: Separators inside a code literal, after which a line break is permitted.
#: Typewriter text carries no hyphenation points, so a literal such as
#: dirty_decay_ms:0,muzzy_decay_ms:0 cannot be broken at all and overruns the
#: text block by more than an inch. Breaking it at its own punctuation is
#: better than letting it stick out of the margin.
CODE_BREAKS = (r"\_", ",", "-", "/", ".", ":")


def code_breaks(escaped: str) -> str:
    for sep in CODE_BREAKS:
        escaped = escaped.replace(sep, sep + r"\allowbreak{}")
    return escaped


#: An escaped underscore that TeX has no reason to break at. Narrow table
#: columns are the one place that matters: ragged2e hyphenates words, but
#: MADV\_DONTNEED is not a word, so it overran its column by 12pt.
LONE_UNDERSCORE = re.compile(r"\\_(?!\\allowbreak)")


def breakable(escaped: str) -> str:
    """Let a cell break after an underscore it would otherwise carry whole."""
    return LONE_UNDERSCORE.sub(r"\\_\\allowbreak{}", escaped)


#: The chapters are written as thesis chapters and are also submitted as a
#: journal manuscript, where the same divisions are sections. Rewriting the
#: word here keeps both framings correct in their own medium, rather than
#: forcing the Markdown to use a term that is wrong in one of them. The
#: numbers are unchanged, because chapter N is section N by construction.
CHAPTER_WORD = re.compile(r"\bChapter (\d)")


def chapter_to_section(escaped: str) -> str:
    """Rewrite "Chapter 5" as "Section~5", after escaping.

    After, not before: the tie it inserts is a LaTeX special, and escaping it
    afterwards would print a literal tilde in the manuscript.
    """
    return CHAPTER_WORD.sub(r"Section~\1", escaped)


def inline(text: str) -> str:
    """Convert one run of Markdown inline markup to LaTeX."""
    pieces = []
    for kind, part in inline_parts(text):
        if kind == "bold":
            pieces.append(r"\textbf{%s}" % escape(part))
        elif kind == "italic":
            pieces.append(r"\textit{%s}" % escape(part))
        elif kind == "code":
            # \texttt over an escaped body: verbatim would not survive inside
            # a table cell or a section heading.
            pieces.append(r"\texttt{%s}" % code_breaks(escape(part)))
        else:
            pieces.append(cite(chapter_to_section(escape(part))))
    return "".join(pieces)


# ------------------------------------------------------------------ builder

#: Heading text arrives numbered ("## 5.10 The swap-free regime"), because the
#: chapters are also read as Markdown. acmart numbers sections itself, so the
#: number is stripped here and the two numberings have to agree -- which they
#: do as long as chapters 1..6 are the only sections, in order.
HEADING_NUMBER = re.compile(r"^\d+(?:\.\d+)*\.?\s+")


class LatexBuilder:
    """Builds the body of the manuscript, one construct at a time."""

    def __init__(self, graphics_root: Path):
        self.out: list[str] = []
        self.graphics_root = graphics_root
        self._list: str | None = None
        self.figures = 0
        self.tables = 0

    # -- lists need an environment, which the parser does not announce ------
    def _close_list(self) -> None:
        if self._list:
            self.out.append(r"\end{%s}" % self._list)
            self.out.append("")
            self._list = None

    def _open_list(self, kind: str) -> None:
        if self._list != kind:
            self._close_list()
            self.out.append(r"\begin{%s}" % kind)
            self._list = kind

    def finish(self) -> str:
        self._close_list()
        return "\n".join(self.out)

    # -- constructs --------------------------------------------------------
    def heading(self, level: int, text: str) -> None:
        self._close_list()
        text = HEADING_NUMBER.sub("", text.strip())
        command = {1: "section", 2: "subsection"}.get(level, "subsubsection")
        self.out.append("")
        self.out.append(r"\%s{%s}" % (command, inline(text)))
        self.out.append("")

    def paragraph(self, text: str) -> None:
        self._close_list()
        self.out.append(inline(text))
        self.out.append("")

    def bullet(self, text: str, numbered: bool = False) -> None:
        self._open_list("enumerate" if numbered else "itemize")
        self.out.append(r"  \item %s" % inline(text))

    def code(self, lines: list[str]) -> None:
        self._close_list()
        self.out.append(r"\begin{verbatim}")
        self.out.extend(lines)
        self.out.append(r"\end{verbatim}")
        self.out.append("")

    def figure(self, caption: str, path: Path) -> None:
        self._close_list()
        if not path.exists():
            sys.exit(f"missing figure: {path}")
        self.figures += 1
        rel = path.resolve().relative_to(self.graphics_root.resolve()).as_posix()
        self.out.append(r"\begin{figure}[htbp]")
        self.out.append(r"  \centering")
        self.out.append(r"  \includegraphics[width=\columnwidth]{%s}" % rel)
        if caption:
            self.out.append(r"  \caption{%s}" % inline(caption))
        self.out.append(r"\end{figure}")
        self.out.append("")

    def table(self, rows: list[list[str]]) -> None:
        self._close_list()
        if not rows:
            return
        self.tables += 1
        columns = max(len(r) for r in rows)

        # Wide tables and tables carrying prose need wrapping columns, or they
        # overrun the text block; narrow numeric ones read better unwrapped.
        widest = max((len(c) for r in rows for c in r), default=0)
        wrap = columns > 4 or widest > 40
        if wrap:
            # \RaggedRight rather than \raggedright: ragged2e keeps hyphenation
            # on, so a long word in a narrow column breaks instead of sticking
            # out past the text block.
            spec = ">{\\RaggedRight\\arraybackslash}X" * columns
            env, arg = "tabularx", r"\columnwidth"
        else:
            spec = "l" * columns
            env, arg = "tabular", None

        header = rows[0]
        body = rows[1:]
        has_header = any(cell.strip() for cell in header)

        self.out.append(r"\begin{center}")
        # Every column pays 2 x \tabcolsep of padding, so at nine columns the
        # default 6pt spends over a quarter of the text block on white space.
        if columns >= 6:
            self.out.append(r"\setlength{\tabcolsep}{3pt}")
        if columns >= 7:
            self.out.append(r"\scriptsize")
        elif columns >= 5:
            self.out.append(r"\footnotesize")
        else:
            self.out.append(r"\small")
        if arg:
            self.out.append(r"\begin{%s}{%s}{%s}" % (env, arg, spec))
        else:
            self.out.append(r"\begin{%s}{%s}" % (env, spec))
        self.out.append(r"\toprule")
        if has_header:
            cells = [r"\textbf{%s}" % breakable(inline(c)) for c in header]
            cells += [""] * (columns - len(cells))
            self.out.append(" & ".join(cells) + r" \\")
            self.out.append(r"\midrule")
        else:
            body = rows[1:]
        for row in body:
            cells = [breakable(inline(c)) for c in row] + [""] * (columns - len(row))
            self.out.append(" & ".join(cells) + r" \\")
        self.out.append(r"\bottomrule")
        self.out.append(r"\end{%s}" % env)
        self.out.append(r"\end{center}")
        self.out.append("")


# -------------------------------------------------------------- front matter

def read_frontmatter(path: Path) -> dict:
    """Pull title, abstract, CCS concepts and keywords out of frontmatter.md.

    Parsed rather than hard-coded so that the prose and the manuscript cannot
    drift apart, and so that the abstract is edited in one place.
    """
    text = path.read_text(encoding="utf-8")
    sections: dict[str, list[str]] = {}
    current = None
    for line in text.splitlines():
        match = re.match(r"^##\s+(.*)$", line)
        if match:
            current = match.group(1).strip().lower()
            sections[current] = []
        elif current:
            sections[current].append(line)

    def body(name: str) -> str:
        return "\n".join(sections.get(name, [])).strip()

    def paragraphs(name: str) -> list[str]:
        chunks = [c.strip() for c in re.split(r"\n\s*\n", body(name)) if c.strip()]
        return [" ".join(c.split()) for c in chunks]

    title = body("title").strip().strip("*")
    # Bullets wrap: the primary concept carries its "(primary, 500)" weight on
    # the following line, and reading only the bullet line would silently
    # demote it to the default weight.
    ccs: list[str] = []
    for ln in sections.get("ccs concepts", []):
        stripped = ln.strip()
        if stripped.startswith(("-", "*")):
            ccs.append(re.sub(r"^[-*]\s*", "", stripped))
        elif stripped and ccs and ln.startswith(" "):
            ccs[-1] += " " + stripped
    return {
        "title": title,
        "abstract": paragraphs("abstract"),
        "ccs": ccs,
        "keywords": " ".join(body("additional key words and phrases").split()),
    }


PREAMBLE = r"""%% Generated by scripts/build_latex.py -- do not edit by hand.
%% Source of truth: the Markdown chapters in docs/.
\documentclass[acmsmall,nonacm]{acmart}

\usepackage{booktabs}
\usepackage{tabularx}
\usepackage{ragged2e}
\usepackage{array}
\usepackage{graphicx}

\setcopyright{none}
\settopmatter{printacmref=false}
\acmJournal{TOMPECS}
\acmYear{2026}
\acmVolume{1}
\acmNumber{1}
\acmArticle{1}
\acmMonth{12}
\graphicspath{{%(graphics)s/}}

\begin{document}

\title[%(shorttitle)s]{%(title)s}

\author{Bodrogean Andrei-Darius}
\affiliation{%%
  \institution{Babe\c{s}-Bolyai University, Faculty of Mathematics and Computer Science}
  \city{Cluj-Napoca}
  \country{Romania}}

\begin{abstract}
%(abstract)s
\end{abstract}

%(ccs)s

\keywords{%(keywords)s}

\maketitle
"""

CLOSING = r"""
\bibliographystyle{ACM-Reference-Format}
\bibliography{references}

\end{document}
"""

#: The CCS block acmart wants, with ACM's importance weights read from the
#: bullet list in frontmatter.md so that the prose and the manuscript cannot
#: disagree about which concept is primary.
def ccs_block(entries: list[str]) -> str:
    out = []
    for entry in entries:
        weight = 300
        if "primary" in entry.lower() or "500" in entry:
            weight = 500
        elif "100" in entry:
            weight = 100
        clean = re.sub(r"\s*\((?:primary,\s*)?\d+\)\s*$", "", entry)
        clean = clean.replace("**", "").strip()
        parts = [p.strip() for p in clean.split("→")]
        path = "~".join(escape(p) for p in parts)
        out.append(r"\ccsdesc[%d]{%s}" % (weight, path))
    return "\n".join(out)


def check_citation_keys(bib: Path) -> None:
    """Fail the build if a mapped key is not in the .bib, or an entry is unmapped."""
    keys = set(re.findall(r"@\w+\{([^,]+),", bib.read_text(encoding="utf-8")))
    mapped = set(CITATION_KEYS.values())
    missing = mapped - keys
    unmapped = keys - mapped
    if missing:
        sys.exit(f"citation keys not in {bib.name}: {sorted(missing)}")
    if unmapped:
        sys.exit(f"{bib.name} entries with no citation number: {sorted(unmapped)}")


def build(docs: Path, chapters: list[str], out_base: Path) -> Path:
    check_citation_keys(docs / "references.bib")
    front = read_frontmatter(docs / "frontmatter.md")
    builder = LatexBuilder(graphics_root=docs)

    for name in chapters:
        path = docs / name
        if not path.exists():
            sys.exit(f"missing chapter: {path}")
        render(path.read_text(encoding="utf-8"), builder, path)

    body = builder.finish()
    preamble = PREAMBLE % {
        "graphics": docs.resolve().as_posix(),
        "title": inline(front["title"]),
        # acmart puts the title in the running head; the full one wraps
        # past \headheight, so the head carries the part before the colon.
        "shorttitle": inline(front["title"].split(":")[0].strip()),
        "abstract": "\n\n".join(inline(p) for p in front["abstract"]),
        "ccs": ccs_block(front["ccs"]),
        "keywords": inline(front["keywords"]),
    }

    out_base.mkdir(parents=True, exist_ok=True)
    tex = out_base / "paper.tex"
    tex.write_text(preamble + "\n" + body + CLOSING, encoding="utf-8")
    shutil.copy(docs / "references.bib", out_base / "references.bib")
    print(f"wrote {tex}")
    print(f"  {len(chapters)} chapters, {builder.tables} tables, "
          f"{builder.figures} figures, {len(body.splitlines())} body lines")
    return tex


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--docs", default=None)
    parser.add_argument("--out", default="build/paper")
    parser.add_argument("--chapters", nargs="*", default=[
        "chapter1-introduction.md",
        "chapter2-background.md",
        "chapter3-related-work.md",
        "chapter4-modelling.md",
        "chapter5-case-study.md",
        "chapter6-conclusions.md",
    ])
    parser.add_argument("--compile", action="store_true",
                        help="run latexmk over the generated .tex")
    parser.add_argument("--latexmk", default="latexmk")
    args = parser.parse_args()

    root = Path(__file__).resolve().parents[1]
    docs = Path(args.docs) if args.docs else root / "docs"
    tex = build(docs, args.chapters, Path(args.out))

    if args.compile:
        cmd = [args.latexmk, "-pdf", "-interaction=nonstopmode",
               "-halt-on-error", tex.name]
        result = subprocess.run(cmd, cwd=tex.parent)
        return result.returncode
    return 0


if __name__ == "__main__":
    sys.exit(main())
