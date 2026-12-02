#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace dgpp::text {

// Immutable, shared compiled expression. Match state belongs to each call,
// so copies and concurrent requests never share mutable PCRE2 state.
class StringConstraint {
 public:
  enum class Syntax { kPattern, kRegex, kLark, kFormat };
  StringConstraint(std::string expression, Syntax syntax);
  // `valid_utf8`: the caller guarantees `text` is valid UTF-8 (a
  // JsonStringDecoder's text), which spares PCRE2 re-validating the whole
  // subject on every call (its UTF check is linear in the text).
  bool accepts(std::string_view text, bool complete, bool valid_utf8 = false) const;
  // A regular Lark grammar can track the future language without its text.
  int initial_state() const;
  int advance(int state, std::string_view character) const;
  bool accepting(int state) const;
 private:
  struct Impl;
  std::shared_ptr<const Impl> impl_;
};

// Decode a JSON string prefix (including its opening quote). Incomplete
// escapes/UTF-8 remain pending until their next byte; invalid encodings fail.
bool decode_json_string_prefix(std::string_view json, std::string* decoded,
                               bool* complete);

// decode_json_string_prefix one byte at a time: the same answers, with the
// text decoded so far kept instead of re-decoded from the opening quote at
// every byte (a grammar asks at every byte of every vocabulary candidate,
// which made apply_patch's mask linear in the patch). Plain ASCII appends;
// an escape or a multi-byte character waits in `pending_` and is decoded by
// decode_json_string_prefix itself once it completes, so the two agree on
// every input, invalid ones included.
class JsonStringDecoder {
 public:
  // false: the bytes so far are not a JSON string prefix (the decoder is
  // then unusable). *grew: the decoded text gained a character.
  bool feed(uint8_t b, bool* grew);
  const std::string& text() const { return text_; }  // always valid UTF-8
  bool complete() const { return closed_; }           // the closing quote came
  bool at_character_boundary() const { return pending_.empty(); }
  void discard_text() { text_.clear(); }

 private:
  std::string text_;
  std::string pending_;  // an incomplete escape or UTF-8 sequence
  bool started_ = false;
  bool closed_ = false;
};

}  // namespace dgpp::text
