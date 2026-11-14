"""Orchestration and analysis for the allocator tail-latency campaign.

Deliberately dependency-free: standard library only, including the tests, which
use ``unittest`` rather than pytest. Two reasons. The machine this runs on
needs a password to install packages, and more importantly a reader who wants
to check these numbers should be able to do so with nothing but a Python
interpreter and the committed run records.
"""

__version__ = "1.0.0"
