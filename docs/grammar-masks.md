# Grammar masks for long constrained strings

Constrained decoding builds a token mask on the host at every decode step:
one full-vocabulary mask per row (`stage_mask_rows`,
`src/engine/graph_engine.hpp`), so two per step with MTP depth 1. For most
grammars the mask comes from precomputed tables. A string with a content
constraint (a `pattern`, a `format`, a regex or Lark grammar, which includes
Codex's `apply_patch`) needs a content-specific mask. For the supported
regular Lark subset, DGPP reuses masks by grammar state. Otherwise
`JsonMachine::mask` walks the vocabulary's byte trie, feeding a copy of the
machine each byte of each candidate (`src/text/json_grammar.cpp`).
Inside a patch line almost the whole vocabulary is allowed (245,228 of the
mask's 248,319 ids at the median patch position, below), so the walk prunes
almost nothing.

The measurements below describe the original slowdown and the incremental
PCRE2 improvement. The finite-state path addresses the remaining growth.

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

Without finite-state matching, mask cost still grows with the string at a
lower slope. Every trie edge copies the cursor and its decoded text, and
every PCRE2 check scans the text from the start. After the changes above,
the trie walk took 37% of the replay's self time and JIT matching about
7%. A 4.6 KB patch still cost about a second per mask by its end.

## Masks cached by constraint state

DGPP builds a finite automaton from the compiled Lark rules when they use
acyclic references, literals, simple regular-expression terminals, grouping,
alternation and ordinary repetition. The compiler bounds the construction at
512 NFA nodes and 256 DFA states. Unsupported syntax and grammars above those
limits use PCRE2. Both paths use the same incremental JSON string decoder.
The DFA sees each completed character and retains only its state, so the
cost of processing another character stays independent of the text already
generated.

Inside one open JSON string, a mask is reusable when one schema cursor
remains, the lexer and decoder are both at a character boundary, and no
enclosing enum tracks the string's exact spelling. The cache lives with the
cursor for that string and holds up to 64 masks. A miss walks the same token
trie, including tokens that cross the closing quote and continue into the
surrounding JSON. A hit copies the cached bitset. Positions inside partial
escapes or UTF-8 characters still walk the trie using the incremental DFA,
so they also avoid rescanning the accumulated patch. The
`json_grammar_applyPatchStateMasksMatchPcre` test compares this path with
the equivalent PCRE2 grammar over complete token masks, including escapes,
surrogate pairs, and tokens that close the JSON wrapper.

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

A general grammar engine such as llguidance would broaden the set of
grammars that can use state-based masks.
