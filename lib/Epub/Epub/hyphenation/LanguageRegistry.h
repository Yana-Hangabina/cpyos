#pragma once

#include <cstddef>
#include <string>

#include "LanguageHyphenator.h"

struct LanguageEntry {
  const char* cliName;
  const char* primaryTag;
  const LanguageHyphenator* hyphenator;
  // The descriptor this language's hyphenator holds a reference to. Exposed so a
  // build that loads tries from storage can install them after construction; in an
  // embedded build it simply points at the copy of the generated descriptor.
  // Mutable through a const entry on purpose -- the bytes arrive later, the
  // hyphenator's reference does not change.
  SerializedHyphenationPatterns* patterns;
};

struct LanguageEntryView {
  const LanguageEntry* data;
  size_t size;

  const LanguageEntry* begin() const { return data; }
  const LanguageEntry* end() const { return data + size; }
};

// Returns the Liang-backed hyphenator for a given primary language tag (e.g., "en", "fr").
// Returns nullptr when the tag is unknown AND when the language has no trie behind
// it, which in a storage-loading build means the dictionary is missing, unreadable
// or corrupt. Callers already treat nullptr as "no pattern breaks", so a missing
// dictionary degrades to the behaviour an unsupported language always had.
const LanguageHyphenator* getLanguageHyphenatorForPrimaryTag(const std::string& primaryTag);

// Exposes the list of supported languages primarily for tooling/tests.
LanguageEntryView getLanguageEntries();
