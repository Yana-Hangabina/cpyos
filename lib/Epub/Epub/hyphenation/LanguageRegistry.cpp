#include "LanguageRegistry.h"

#include <algorithm>
#include <array>

#include "HyphenationCommon.h"
#include "HyphenationEmbedding.h"

#if defined(CROSSPOINT_EMBED_HYPHENATION)
#include "generated/hyph-de.trie.h"
#include "generated/hyph-en.trie.h"
#include "generated/hyph-es.trie.h"
#include "generated/hyph-fi.trie.h"
#include "generated/hyph-fr.trie.h"
#include "generated/hyph-it.trie.h"
#include "generated/hyph-pl.trie.h"
#include "generated/hyph-pt.trie.h"
#include "generated/hyph-ru.trie.h"
#include "generated/hyph-sv.trie.h"
#include "generated/hyph-uk.trie.h"
#else
// The trie bytes are not in this image: they are read from /hyphen.dat or from the
// data partition on first use. This is the only place in lib/Epub that reaches the
// loader, and it is compiled out of every build that embeds the tries, which is what
// keeps test/hyphenation_eval and test/korean_line_breaking free of HalStorage.
#include "HyphenationStore.h"
#endif

namespace {

// Each hyphenator holds a *reference* to its descriptor, so the descriptor has to be
// an object with static lifetime that outlives the hyphenator. Where the bytes come
// from is the only thing that differs between builds: embedded builds copy them out
// of the generated header, storage builds leave the descriptor empty and fill it in
// on first use (see getLanguageHyphenatorForPrimaryTag below).
#if defined(CROSSPOINT_EMBED_HYPHENATION)
#define CROSSPOINT_HYPHENATION_PATTERNS(NAME, EMBEDDED) SerializedHyphenationPatterns NAME = EMBEDDED
#else
#define CROSSPOINT_HYPHENATION_PATTERNS(NAME, EMBEDDED) SerializedHyphenationPatterns NAME{}
#endif

// English hyphenation patterns (3/3 minimum prefix/suffix length)
CROSSPOINT_HYPHENATION_PATTERNS(englishPatterns, en_patterns);
CROSSPOINT_HYPHENATION_PATTERNS(frenchPatterns, fr_patterns);
CROSSPOINT_HYPHENATION_PATTERNS(germanPatterns, de_patterns);
CROSSPOINT_HYPHENATION_PATTERNS(russianPatterns, ru_patterns);
CROSSPOINT_HYPHENATION_PATTERNS(spanishPatterns, es_patterns);
CROSSPOINT_HYPHENATION_PATTERNS(italianPatterns, it_patterns);
CROSSPOINT_HYPHENATION_PATTERNS(polishPatterns, pl_patterns);
CROSSPOINT_HYPHENATION_PATTERNS(swedishPatterns, sv_patterns);
CROSSPOINT_HYPHENATION_PATTERNS(ukrainianPatterns, uk_patterns);
CROSSPOINT_HYPHENATION_PATTERNS(finnishPatterns, fi_patterns);
CROSSPOINT_HYPHENATION_PATTERNS(portuguesePatterns, pt_patterns);

#undef CROSSPOINT_HYPHENATION_PATTERNS

LanguageHyphenator englishHyphenator(englishPatterns, isLatinLetter, toLowerLatin, 3, 3);
LanguageHyphenator frenchHyphenator(frenchPatterns, isLatinLetter, toLowerLatin);
LanguageHyphenator germanHyphenator(germanPatterns, isLatinLetter, toLowerLatin);
LanguageHyphenator russianHyphenator(russianPatterns, isCyrillicLetter, toLowerCyrillic);
LanguageHyphenator spanishHyphenator(spanishPatterns, isLatinLetter, toLowerLatin);
LanguageHyphenator italianHyphenator(italianPatterns, isLatinLetter, toLowerLatin);
LanguageHyphenator swedishHyphenator(swedishPatterns, isLatinLetter, toLowerLatin);
LanguageHyphenator ukrainianHyphenator(ukrainianPatterns, isCyrillicLetter, toLowerCyrillic);
LanguageHyphenator polishHyphenator(polishPatterns, isLatinLetter, toLowerLatin);
LanguageHyphenator finnishHyphenator(finnishPatterns, isLatinLetter, toLowerLatin);
LanguageHyphenator portugueseHyphenator(portuguesePatterns, isLatinLetter, toLowerLatin);

using EntryArray = std::array<LanguageEntry, 11>;

const EntryArray& entries() {
  static const EntryArray kEntries = {{{"english", "en", &englishHyphenator, &englishPatterns},
                                       {"french", "fr", &frenchHyphenator, &frenchPatterns},
                                       {"german", "de", &germanHyphenator, &germanPatterns},
                                       {"russian", "ru", &russianHyphenator, &russianPatterns},
                                       {"spanish", "es", &spanishHyphenator, &spanishPatterns},
                                       {"italian", "it", &italianHyphenator, &italianPatterns},
                                       {"polish", "pl", &polishHyphenator, &polishPatterns},
                                       {"swedish", "sv", &swedishHyphenator, &swedishPatterns},
                                       {"ukrainian", "uk", &ukrainianHyphenator, &ukrainianPatterns},
                                       {"finnish", "fi", &finnishHyphenator, &finnishPatterns},
                                       {"portuguese", "pt", &portugueseHyphenator, &portuguesePatterns}}};
  return kEntries;
}

}  // namespace

const LanguageHyphenator* getLanguageHyphenatorForPrimaryTag(const std::string& primaryTag) {
  const auto& allEntries = entries();
  const auto it = std::find_if(allEntries.begin(), allEntries.end(),
                               [&primaryTag](const LanguageEntry& entry) { return primaryTag == entry.primaryTag; });
  if (it == allEntries.end()) return nullptr;

#if !defined(CROSSPOINT_EMBED_HYPHENATION)
  // Lazy, and one language at a time: reading an English book must not pay for the
  // 206 KB German trie. The store latches both outcomes per language, so a card with
  // no dictionary is probed once per session rather than once per section.
  //
  // Called on the layout task, from Hyphenator::setPreferredLanguage. Installing
  // into the descriptor is a plain 3-field write with no other writer, but it is not
  // atomic: layout must not be running concurrently on another task, which is
  // already true of the page cache this feeds.
  if (it->patterns->data == nullptr) {
    SerializedHyphenationPatterns loaded{};
    if (hyphenation::HyphenationStore::shared().patterns(it->primaryTag, loaded) && loaded.data != nullptr) {
      *it->patterns = loaded;
    }
  }
#endif

  // No trie bytes means no pattern breaks, and nullptr is the answer every caller
  // already handles: explicit hyphens, soft hyphens and apostrophe contractions
  // still break, and ParsedText's emergency fallback still applies. A missing
  // dictionary therefore degrades to what an unsupported language always did,
  // rather than introducing a second kind of "cannot hyphenate".
  return it->hyphenator->hasPatterns() ? it->hyphenator : nullptr;
}

LanguageEntryView getLanguageEntries() {
  const auto& allEntries = entries();
  return LanguageEntryView{allEntries.data(), allEntries.size()};
}
