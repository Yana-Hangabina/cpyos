// Host regression for the release tag a build's data packs travel under.
//
// This compiles the shipped header (src/network/PackRelease.h), not a re-typed copy: the
// device derives a tag from its version and the release workflow chooses the tag it publishes
// under, so a drift between the two is a permanent 404 on the device and a green host suite.
// That is exactly what happened to 0.8.8's Plus pack channel.
//
// The cases below are the two publishing shapes that exist, plus the test-build rewrite:
//   * shared release  0.8.8-e4p          -> cpyos-0.8.8        (then cpyos-plus-0.8.8)
//   * plus-only tag   X.Y.Z-plus-testN-e4p -> cpyos-plus-X.Y.Z-testN (then cpyos-X.Y.Z-testN)
#include <cstdio>
#include <cstring>
#include <string>

#include "network/PackRelease.h"

namespace pr = pack_release;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(const bool ok, const char* what, int line) {
  ++g_checks;
  if (ok) return;
  ++g_failures;
  std::printf("FAIL line %d: %s\n", line, what);
}

#define CHECK(expr) check((expr), #expr, __LINE__)
#define CHECK_STR(actual, expected)                                                  \
  do {                                                                               \
    const std::string a = (actual);                                                  \
    const std::string b = (expected);                                                \
    ++g_checks;                                                                      \
    if (a != b) {                                                                    \
      ++g_failures;                                                                  \
      std::printf("FAIL line %d: %s\n   actual:   %s\n   expected: %s\n", __LINE__,  \
                  #actual, a.c_str(), b.c_str());                                    \
    }                                                                                \
  } while (0)

void base_shapes() {
  CHECK_STR(pr::baseFromVersion("0.8.8-e4p"), "0.8.8");
  CHECK_STR(pr::baseFromVersion("0.9.0-field2-e4p"), "0.9.0-field2");
  CHECK_STR(pr::baseFromVersion("0.8.8"), "0.8.8");
  CHECK_STR(pr::baseFromVersion("0.4.0-plus-test1-e4p"), "0.4.0-test1");
  CHECK_STR(pr::baseFromVersion(nullptr), "");
  CHECK_STR(pr::baseFromVersion(""), "");
  // A device tag in the middle is not a suffix and must survive.
  CHECK_STR(pr::baseFromVersion("0.8.8-e4p-extra"), "0.8.8-e4p-extra");
}

void test_build_detection() {
  CHECK(pr::isTestVersion("0.4.0-plus-test1-e4p"));
  CHECK(pr::isTestVersion("0.4.0-plus-test12-e4p"));
  CHECK(!pr::isTestVersion("0.8.8-e4p"));
  CHECK(!pr::isTestVersion("0.8.8-testing-e4p"));
  CHECK(!pr::isTestVersion(nullptr));
}

void shared_release_tries_the_shared_tag_first() {
  const pr::Tags tags = pr::tagsFor("0.8.8-e4p");
  CHECK(!tags.empty());
  CHECK_STR(tags.primary, "cpyos-0.8.8");
  CHECK_STR(tags.fallback, "cpyos-plus-0.8.8");
}

void plus_only_tag_is_the_fallback_of_a_shared_release() {
  // The 0.8.8 remedy: a Plus-only tag carries the same packs. Order is primary-then-fallback
  // for a shared build, but the fallback must actually be there.
  const pr::Tags tags = pr::tagsFor("0.8.8-e4p");
  CHECK_STR(pr::urlFor(tags.fallback, "plus-packs.txt"),
            "https://github.com/Yana-Hangabina/cpyos/releases/download/cpyos-plus-0.8.8/plus-packs.txt");
}

void test_build_tries_the_plus_tag_first() {
  const pr::Tags tags = pr::tagsFor("0.4.0-plus-test1-e4p");
  CHECK_STR(tags.primary, "cpyos-plus-0.4.0-test1");
  CHECK_STR(tags.fallback, "cpyos-0.4.0-test1");
}

void urls_are_built_from_one_place() {
  CHECK_STR(pr::urlFor("cpyos-0.8.8", "plus-packs.txt"),
            "https://github.com/Yana-Hangabina/cpyos/releases/download/cpyos-0.8.8/plus-packs.txt");
  CHECK_STR(pr::urlFor("cpyos-plus-0.8.8", "plus-i18n_pack.dat"),
            "https://github.com/Yana-Hangabina/cpyos/releases/download/cpyos-plus-0.8.8/plus-i18n_pack.dat");
  CHECK_STR(pr::urlFor("cpyos-0.8.8", nullptr),
            "https://github.com/Yana-Hangabina/cpyos/releases/download/cpyos-0.8.8/");
}

void no_version_means_no_tags() {
  CHECK(pr::tagsFor(nullptr).empty());
  CHECK(pr::tagsFor("").empty());
}

void both_tags_name_the_same_base() {
  // The two candidates must differ by the prefix only; a typo in one of them is a 404 nobody
  // would notice until a release lands under that shape.
  const pr::Tags shared = pr::tagsFor("0.8.8-e4p");
  const std::string expected = "cpyos-plus-" + pr::baseFromVersion("0.8.8-e4p");
  CHECK_STR(shared.fallback, expected);
  const pr::Tags test = pr::tagsFor("0.4.0-plus-test1-e4p");
  CHECK_STR(test.fallback, "cpyos-" + pr::baseFromVersion("0.4.0-plus-test1-e4p"));
}

}  // namespace

int main() {
  base_shapes();
  test_build_detection();
  shared_release_tries_the_shared_tag_first();
  plus_only_tag_is_the_fallback_of_a_shared_release();
  test_build_tries_the_plus_tag_first();
  urls_are_built_from_one_place();
  no_version_means_no_tags();
  both_tags_name_the_same_base();

  if (g_failures != 0) {
    std::printf("pack_release: %d of %d checks FAILED\n", g_failures, g_checks);
    return 1;
  }
  std::printf("pack_release: %d checks passed\n", g_checks);
  return 0;
}