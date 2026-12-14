#pragma once

#if defined(CROSSPOINT_PLUGIN_RUNTIME)

#include <string>

// Structural gate for anything a converter committed. A converter is a
// third-party ELF module: it can crash mid-write, write a truncated stream, or
// hand back a ZIP that has no package document. The reader would then say
// "Failed to index - invalid book", which points at the user's source file
// instead of at the converter. Checking the container before it replaces a
// previously good output turns that into a describable conversion failure.
namespace epub_validation {

// True when `path` is a ZIP archive that contains META-INF/container.xml, whose
// rootfile entry exists and is non-empty, and whose OPF has a <spine> with at
// least one <itemref>. On failure `reason` is a short English phrase suitable
// for a log line or a one-line notice (never file contents or a full path).
//
// Memory: the container is small (capped at kMaxContainerBytes); the package
// document is streamed through 1 KB buffers, so a book with a multi-megabyte
// OPF costs no more RAM than a small one. No exceptions are thrown.
bool validateEpubFile(const std::string& path, std::string& reason);

}  // namespace epub_validation

#endif  // CROSSPOINT_PLUGIN_RUNTIME
