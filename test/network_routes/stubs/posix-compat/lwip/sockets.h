#pragma once
// Host-test shim, NOT a stand-in for the device's socket implementation.
//
// Why this exists: src/network/DownloadProbe.cpp includes <lwip/sockets.h> on the two
// device targets, and there is no lwIP on a Mac. The real headers are present in the
// installed SDK -- esp32 / esp32s3 / esp32c3 each ship
// framework-arduinoespressif32-libs/<chip>/include/lwip/include/lwip/sockets.h -- so the
// include *name* is a fact about the tree, not a guess, and network/CrossPointWebServer.cpp
// already includes it on the shipping readpico target.
//
// This shim forwards to the host's own BSD sockets so the *code* -- socket()/fcntl()
// O_NONBLOCK/connect()/select()/getsockopt(SO_ERROR)/close(), which is what lwIP exposes
// under the same names -- gets type-checked instead of being committed untested. It proves
// the call shapes and argument types. It does not prove lwIP's behaviour, and nothing here
// should be read as claiming that.
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
