# Grammar masks for long constrained strings

Constrained decoding builds a token mask on the host at every decode step:
one full-vocabulary mask per row (`stage_mask_rows`,
`src/engine/graph_engine.hpp`), so two per step with MTP depth 1. For most
grammars the mask comes from precomputed tables. A string with a content
constraint (a `pattern`, a `format`, a regex or Lark grammar, which includes
every custom tool's input such as Codex's `apply_patch`) cannot use them:
`JsonMachine::mask` walks the vocabulary's byte trie instead, feeding a copy
of the machine each byte of each candidate (`src/text/json_grammar.cpp`).
Inside a patch line almost the whole vocabulary is allowed (245,228 of the
mask's 248,319 ids at the median patch position, below), so the walk prunes
almost nothing and visits most of the trie at every step.

This document records what that cost, what was changed (2026-10-14), and
the design that would remove the remaining cost.

## Measurement

The source is a Codex session at a 32K window on one Spark (2026-10-13). One
response wrote a 324-byte `apply_patch` call. Its decode step, 43.8 ms
before the patch, rose over the patch to 3056.0 ms (the server's 10-second
`stats` lines), and the request decoded 354 tokens in 84.2 s.

The turn was replayed on the host: its reasoning, text and patch from
Codex's session log, rendered by the checkpoint's template, encoded by the
real tokenizer (354 ids, the server's count) and fed to the real grammar,
timing a full mask at every id. Before the patch a mask took at most
0.16 ms; inside it, up to seconds. With the one unknown (how many of the
request's tokens fell in its first stats window) fitted, the replay's
predicted step time matched five of the seven stats windows within 12%
over a 30x range, and the other two within 1.64x. The slowdown is the
mask, not the device.

Per-step cost grew with the string so far because, at every byte of every
trie node, the cursor copied the JSON literal so far, re-decoded it from
the opening quote, and PCRE2 re-validated its UTF-8 and re-matched it from
the start. Profile of the replay with JIT (`perf`, self time):
`decode_json_string_prefix` with the `push_back` calls it makes, about
30-40%; the trie walk, `malloc` and cursor copies, about 20-25%;
`_pcre2_valid_utf_8`, 6-7%; the JIT match itself, 5-8%.

## Changes made

| Version | Predicted mask time, replayed request | Full mask, long patch at id 200 / 600 / 1000 / 1400 |
| --- | ---: | --- |
| Server's code (interpreted PCRE2) | 99.3 s | 1838 / 5127 / 8349 / 11470 ms |
| PCRE2 JIT | 37.7 s | 902 / 2442 / 3942 / 5424 ms |
| JIT, incremental decoding, no UTF re-check | 13.0 s | 248 / 578 / 855 / 1131 ms |

"Predicted mask time" sums two masks per step at 1.84 tokens per step (the
request's MTP rate). The long patch is the 4,653-byte fixture from the
October prototype's `qwen_custom_tool_history_renders_as_generated` test
(`032588c9`). These figures are single runs on a noisy host.'

- String constraints are JIT-compiled (`pcre2_jit_compile` for complete
  and hard-partial matching), with an 8 MiB JIT stack per thread.
- `JsonStringDecoder` (`src/text/string_constraint.hpp`) keeps the decoded
  text in the cursor. Plain ASCII appends; an escape or a multi-byte
  character waits in a small pending buffer and is decoded by
  `decode_json_string_prefix` itself when it completes, so the two agree on
  every input. `json_grammar_incrementalStringDecoderEqualsPrefixDecode`
  checks that at every prefix of 20,000 random strings weighted toward
  escapes, surrogate pairs and invalid UTF-8. The constraint is asked again
  only when the text gains a character or closes.
- The decoder's text is valid UTF-8 by construction, so the grammar passes
  `PCRE2_NO_UTF_CHECK`.

The cost is still linear in the string, at a lower slope: every trie edge
copies the cursor and with it the decoded text, and every check scans the
text from its start. After the changes the trie walk is the largest self
time (37%) and the JIT match about 7%. A 4.6 KB patch still costs about a
second per mask by its end.

## Design: masks cached by constraint state

The remaining cost goes away only if a mask stops depending on the text
so far. The approach llguidance and XGrammar take: run the constraint as an
automaton, and cache the mask by automaton state.

**State.** Inside a constrained JSON string the machine's future depends on
three things: the JSON-escape decoder's state (none, after `\`, inside
`\uXXXX`, inside a surrogate pair, inside a multi-byte character), the
constraint's automaton state, and the closing-quote rule. For a regular
constraint the automaton is a DFA over bytes, so the product is finite.
For `apply_patch` it is small: the grammar's states are "at a line start",
"inside a header", "inside a `+`/`-`/` ` line", and their literals'
positions.

**Mask.** `mask(state)` is the trie walk run over the product automaton
instead of over a copied machine: an edge is one DFA transition and one
decoder transition, a few integer operations with no copy and no rescan.
Each state's mask is computed once and memoized in a map from state to
mask words (7,760 32-bit words, 31,040 bytes, for the mask's 248,319
ids). Inside a patch line the
state repeats at almost every step, so a step costs a lookup and a copy of
the mask words. A long patch is then as cheap as a short one.

**Building the DFA.** The Lark compiler already lowers a grammar to a
regex. A regular grammar (repetition and right recursion only, as
`apply_patch` is: `hunk+`, `(change_context | change_line)+`) lowers
instead to an NFA by Thompson's construction over bytes (UTF-8 classes
expanded to byte sequences), determinized lazily: a DFA state is a set of
NFA states, created the first time it is reached and bounded in number,
with the mask cache cleared if the bound is hit. A constraint that is not
regular (true recursion, backreferences, lookaround in a `pattern`) keeps
today's path: the automaton compiler refuses it and the cursor falls back
to the decoder plus PCRE2.

**Correctness.** The existing oracle covers it: `mask_brute_force`
simulates every token, and `json_grammar_maskEqualsBruteForceOnRandomWalks`
compares it with the fast mask on random walks. The same walks over
regex and Lark constraints, plus the `apply_patch` replay accepting every
id of a real turn, gate the cache. The DFA's accept and partial-accept
answers can also be checked against PCRE2 on the same strings, since
PCRE2 stays for the fallback.

**Alternatives.**

- *llguidance* (Rust) implements this design, with a Lark front end
  for the dialect OpenAI's custom-tool grammars (Codex's among them) are
  written in, and a C API. Nixpkgs packages it only as a Python module (1.8.0), so DGPP would
  build the Rust library in its flake; that adds a Rust toolchain to the
  build.
- *XGrammar* (C++) precomputes context-independent token masks per grammar
  state, but its grammar language is EBNF, not Lark, and Nixpkgs ships it
  only as a Python module (0.2.8).
- *PCRE2's DFA matcher* (`pcre2_dfa_match` with `PCRE2_DFA_RESTART`)
  resumes a partial match on new bytes, which removes the rescan but not
  the per-node copy (now of its workspace), and gives no state to cache by.
  Its behaviour with the Lark compiler's named subroutines under partial
  matching has not been checked.

The in-tree automaton is the smallest change that removes the cost for
every regular constraint without a new toolchain; llguidance is the
choice if non-regular Lark grammars need to be fast too.
