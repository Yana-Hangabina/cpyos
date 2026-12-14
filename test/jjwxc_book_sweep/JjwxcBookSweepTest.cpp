#include <gtest/gtest.h>

#include <cstring>
#include <string>

#include "JjwxcBookSweep.h"

namespace {

std::string idOf(const char* name) {
  char id[jjwxc_book_sweep::kNovelIdCap] = {};
  return jjwxc_book_sweep::novelIdFromBookName(name, id, sizeof(id)) ? std::string(id) : std::string();
}

}  // namespace

TEST(JjwxcBookSweep, TakesTheIdAfterTheLastDash) {
  // finalBookPath() is "<title>-<id>.epub"; the numeric JJWXC id ends the name.
  EXPECT_EQ(idOf("斗破苍穹-123456.epub"), "123456");
  // A title may itself contain '-' or end with one.
  EXPECT_EQ(idOf("a-b-c-42.epub"), "42");
  EXPECT_EQ(idOf("title--42.epub"), "42");
  EXPECT_EQ(idOf("42.only-title.epub"), "title");
}

TEST(JjwxcBookSweep, RejectsAnythingThatIsNotAFinishedBookName) {
  EXPECT_EQ(idOf("42.epub"), "");          // no separator before the id
  EXPECT_EQ(idOf("book-.epub"), "");       // empty id
  EXPECT_EQ(idOf(".epub"), "");            // no stem at all
  EXPECT_EQ(idOf("book-42.txt"), "");      // not an EPUB
  EXPECT_EQ(idOf("book-42.epub.part"), "");  // temp sibling, never swept as a book
  EXPECT_EQ(idOf("book-42.EPUB"), "");     // the writer emits lowercase only
  EXPECT_EQ(idOf(""), "");
}

TEST(JjwxcBookSweep, RejectsIdsThatCannotBeAStoredRecord) {
  // A 16-byte id cannot fit NovelRecord::novelId's 16-byte buffer (15 + NUL).
  EXPECT_EQ(idOf("title-1234567890123456.epub"), "");
  EXPECT_EQ(idOf("title-123456789012345.epub"), "123456789012345");
}

TEST(JjwxcBookSweep, NullInputsAreNotACrash) {
  EXPECT_FALSE(jjwxc_book_sweep::novelIdFromBookName(nullptr, nullptr, 0));
  char id[jjwxc_book_sweep::kNovelIdCap] = {};
  EXPECT_FALSE(jjwxc_book_sweep::novelIdFromBookName("book-42.epub", id, 0));
  EXPECT_FALSE(jjwxc_book_sweep::novelIdFromBookName("book-42.epub", nullptr, sizeof(id)));
}