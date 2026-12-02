#pragma once

// Host-test stub: the real header self-gates on VectorFontSupport.h's
// CROSSPOINT_VECTOR_FONTS (PSRAM boards only). Host builds leave the gate off,
// so FontCacheManager.cpp compiles none of its TTF dispatch and only needs the
// macro and the forward-declared pointer type.
#define CROSSPOINT_VECTOR_FONTS 0

class TtfEpdFont;
