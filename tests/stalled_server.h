// A server on this computer whose downloads hang: it takes each connection,
// sends what it was given (a Python string's contents) and says no more. In
// Python, as the tests have no sockets of their own; without it they are
// skipped.
#pragma once

#include <SDL3/SDL.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "app/build_tools.h"
#include "app/child_process.h"
#include "test.h"

namespace bd_test {

class StalledServer {
 public:
  explicit StalledServer(const std::string& sends) {
    const bd::app::FoundTool python = bd::app::find_python();
    if (!python.found) SKIP("there is no Python for the server");
    std::vector<std::string> args = python.command;
    args.emplace_back("-c");
    args.push_back(
        "import socket\n"
        "s = socket.socket()\n"
        "s.settimeout(120)\n"
        "s.bind(('127.0.0.1', 0))\n"
        "s.listen()\n"
        "print(s.getsockname()[1], flush=True)\n"
        "kept = []\n"
        "while True:\n"
        "    kept.append(s.accept()[0])\n"
        "    kept[-1].sendall(b'" + sends + "')\n");
    std::string error;
    REQUIRE(process_.start(args, false, error));
    const std::uint64_t until = SDL_GetTicks() + 20000;
    while (port_.empty() && SDL_GetTicks() < until) {
      process_.poll([&](std::string_view line) { port_ = std::string(line); });
      SDL_Delay(10);
    }
    REQUIRE(!port_.empty());
  }
  ~StalledServer() { process_.kill(); }
  // Its address and port, for a link.
  std::string address() const { return "127.0.0.1:" + port_; }

 private:
  bd::app::ChildProcess process_;
  std::string port_;
};

}  // namespace bd_test
