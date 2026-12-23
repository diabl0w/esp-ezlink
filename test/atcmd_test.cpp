/* PC test for the in-band command matcher:
 *   g++ -std=c++17 -Wall -Wextra -I. test/atcmd_test.cpp atcmd.cpp -o /tmp/t && /tmp/t */
#ifndef ARDUINO                      // the firmware build may pick up this directory
#include "atcmd.h"
#include <stdio.h>
#include <random>
#include <string>

static std::string g_log, g_run;     // "[data]" runs merged, commands as <...>
static void endRun() { if (!g_run.empty()) { g_log += "[" + g_run + "]"; g_run.clear(); } }
static const AtSink SINK = {
  [](const uint8_t *b, size_t n) { g_run.append((const char *)b, n); },
  [](uint32_t b, uint8_t s, uint8_t p) {
    endRun();
    g_log += "<U" + std::to_string(b) + "," + std::to_string(s) + "," + std::to_string(p) + ">";
  },
  [](bool d, bool r) { endRun(); g_log += d ? "<1" : "<0"; g_log += r ? "1>" : "0>"; },
};

static std::string run(const std::string &in, size_t chunk) {
  g_log.clear(); g_run.clear(); atReset();
  for (size_t i = 0; i < in.size(); i += chunk) {
    const std::string part = in.substr(i, chunk);
    atFeed(SINK, (const uint8_t *)part.data(), part.size(), 0);
  }
  atPoll(SINK, 1000);
  endRun();
  return g_log;
}

int main() {
  int bad = 0, n = 0;
  auto check = [&](const std::string &got, const std::string &want) {
    n++;
    if (got != want) { bad++; printf("FAIL got %s\n     want %s\n", got.c_str(), want.c_str()); }
  };
  const struct { const char *in, *want; } T[] = {
    { "AT+DTR=0,1\n",                          "<01>" },
    { "AT+DTR=0,1\nAT+DTR=1,0\nAT+DTR=0,0\n",  "<01><10><00>" },
    { "xAT+DTR=1,1\ny",                        "[x]<11>[y]" },
    { "abAT+UART=115200,0,2\nAT+DTR=1,0\ncd",  "[ab]<U115200,0,2><10>[cd]" },
    { "AT+UART=921600\r",                      "<U921600,0,0>" },
    { "AAT+DTR=1,0\n",                         "[A]<10>" },
    { "AT+AT+DTR=1,0\n",                       "[AT+]<10>" },
    { "AT+UAT+DTR=1,0\n",                      "[AT+U]<10>" },
    { "AT+UART=12AT+DTR=1,0\n",                "[AT+UART=12]<10>" },
    { "AT+DTR=2,0\n",                          "[AT+DTR=2,0\n]" },
    { "AT+DTR=1\n",                            "[AT+DTR=1\n]" },
    { "AT+DTR=1,0x\n",                         "[AT+DTR=1,0x\n]" },
    { "AT+GMR\r\n",                            "[AT+GMR\r\n]" },
    { "end in A",                              "[end in A]" },
    { "end in AT+",                            "[end in AT+]" },
  };
  for (auto &t : T)
    for (size_t chunk : { 1, 2, 3, 5, 7, 1000 }) check(run(t.in, chunk), t.want);
  check(run("AT+UART=" + std::string(60, '1') + "\n", 9),
        "[AT+UART=" + std::string(60, '1') + "\n]");

  std::mt19937 rng(1);               // binary data survives, biased towards near-misses
  const std::string alpha = "AT+UDR=01,\n";
  for (int r = 0; r < 2000; r++) {
    std::string s;
    for (int i = 0; i < 700; i++)
      s += rng() % 3 ? alpha[rng() % alpha.size()] : (char)(rng() & 0xFF);
    const std::string whole = run(s, 100000);
    check(run(s, 1 + rng() % 300), whole);
    if (whole.find("<") == std::string::npos) check(whole, "[" + s + "]");
  }
  printf("%d checks, %d failed\n", n, bad);
  return bad != 0;
}
#endif
