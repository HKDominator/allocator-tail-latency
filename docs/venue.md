# Target venue, and what the format requirement follows from

The lab asks for a prestigious journal in the field, chosen deliberately, with
the manuscript prepared to that journal's author guidelines. This file records
the choice and the reasoning, because the reasoning is the part that is marked
and because the format decisions in the rest of the repository follow from it.

## The choice

**ACM Transactions on Modeling and Performance Evaluation of Computing Systems
(TOMPECS).** A quarterly peer-reviewed ACM journal.

## Why this one

The decision rests on what this paper's contribution actually is. It does not
propose an allocator. It proposes a *way of measuring* allocators — a pressure
axis, a crossed design, a per-allocation latency distribution recorded out to
p99.9, and a per-mechanism attribution of the samples above a declared
threshold — and then demonstrates it at pilot scale. TOMPECS states that it
publishes work on the modeling, analysis and performance evaluation of
computing systems, and names experimental design, instrumentation techniques
and workload characterisation among the methods it is interested in developing
and assessing. Those three are precisely the contribution being claimed, which
makes this a scope match rather than a venue that would merely tolerate the
paper.

Two secondary reasons, both practical:

- ACM journals require a CCS classification and the ACM Reference Format. The
  lab separately requires an ACM classification and a properly formatted
  bibliography, so the venue's own guidelines satisfy a requirement that would
  otherwise have to be bolted on.
- The allocator literature this work argues with — [2], [3], [10], [17], [20],
  [23], [25] — is overwhelmingly ACM-published, so the reference list and the
  expected reader are already in the same place.

## Why not the obvious alternatives

**ACM TOCS** carries more prestige and would be the first instinct. It is the
wrong fit on substance: TOCS expects contributions to the design,
implementation or analysis of computer systems, and the empirical bar set by
its recent allocator-adjacent work is fleet-scale evidence of the kind [9],
[11], [17] and [24] supply. A pilot campaign on one virtualised node, honestly
labelled as such, is not that paper. Choosing a venue whose reviewers would
reject the work for a reason I can predict in advance is not a defensible
choice.

**ISMM, ASPLOS, PLDI** are where most of the cited work appeared, and where a
mature version of this work would go. They are conferences; the lab asks for a
journal, so they are out on a formality rather than on fit.

**Software: Practice and Experience** and **Journal of Systems and Software**
would both accept a measurement harness as an artifact contribution. Neither is
a performance-evaluation venue, and the claim here is a performance-evaluation
claim — that a measurement regime reveals an effect other regimes cannot see.
The reviewing expertise is in the wrong place.

**A note on impact factors.** The aggregator figures quoted for TOMPECS are low
relative to TOCS, and that is a real cost of this choice. It is accepted
deliberately: scope fit and reviewer expertise decide where work is read, and a
rejection from a higher-impact venue on grounds of scale would cost a year.

## What the choice commits the manuscript to

From the ACM author guidelines current at the time of writing:

- The **`acmart` document class**, Primary Article Template version 2.16
  (28 August 2025), in the **`acmsmall`** journal style, which is the style all
  but three ACM journals use.
- The class is loaded as `\documentclass[acmsmall,nonacm]{acmart}`. `acmsmall`
  is single column already, so nothing further is needed for that. Note that the
  class treats `manuscript`, `acmsmall` and the `sig*` styles as values of one
  `format` key, so passing `acmsmall` and `manuscript` together keeps only the
  last one named. This build did exactly that for a while, and was typeset as a
  letterpaper manuscript rather than in the journal style at all -- with the
  asymmetric two-sided margins `geometry` gives a `twoside` document by default,
  so the text block sat 73.7pt from the left on odd pages and 110.6pt on even
  ones. The log line `Using format acmsmall, number 1` is what confirms the
  style actually in force.
- ACM asks for **line numbers** on a submitted manuscript, which the class adds
  under its `review` option. They are off in the artifact built here, which is
  read as a paper rather than annotated against line numbers; restoring them for
  a real submission is a one-word change.
- **No alterations to page length, layout or dimensions.** ACM returns
  manuscripts that change them.
- **CCS concepts** generated from ACM's own CCS tool, plus author keywords.
- **ACM Reference Format** for every entry, which `docs/references.md` already
  follows, and ACM's numeric in-text citation style.
- Double-anonymous review is available through the class's `anonymous` option;
  whether TOMPECS requires it is to be confirmed against the journal's own page
  before any real submission. The lab submission is not anonymised, since
  authorship is the thing being graded.

The practical consequence for this repository is that the chapters stay in
Markdown as the single source of truth and are rendered into the submission
artifact, rather than being rewritten in the template by hand. What changes is
the renderer's target, not the prose.

## Building the manuscript

Two renderers read the same chapters through the same parser
(`scripts/mdparse.py`), so a construct cannot render correctly in one output and
silently wrongly in the other.

```sh
# The acmart manuscript, which is the submission artifact.
export PATH=$HOME/texlive/2026/bin/x86_64-linux:$PATH
python3 scripts/build_latex.py --out build/paper --compile

# The .docx, which carries the same chapters plus the front matter and the
# hand-formatted reference list, for reading and for commenting.
python3 scripts/build_document.py --out ../Lab9_12-Research-Paper.docx \
        --no-title-page --chapters frontmatter.md chapter1-introduction.md \
        chapter2-background.md chapter3-related-work.md chapter4-modelling.md \
        chapter5-case-study.md chapter6-conclusions.md references.md
```

TeX Live lives under `$HOME/texlive/2026` rather than in `/usr`: it was
installed unprivileged, with `install-tl --profile`, because the machine's
`sudo` was not available to the session that did it. `scheme-basic` plus
`tlmgr install acmart latexmk` and the dependency closure is enough; nothing
system-wide was touched, and deleting that one directory removes it.

The reference list in the PDF is produced by `ACM-Reference-Format.bst` from
`docs/references.bib`. `docs/references.md` is the same data formatted by hand
for the .docx, and `scripts/build_latex.py` fails the build if the two drift:
every citation number must map to a key that exists in the `.bib`, and every
entry in the `.bib` must have a citation number.
