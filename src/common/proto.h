// 插件 <-> 引擎进程。一条 SOCK_STREAM socketpair；请求严格按顺序处理，每条请求恰好一条回复。
#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace proto {
enum Req : uint8_t {
  Text = 'k',
  Back = 'b',
  Select = 's',
  Space = ' ',
  Enter = 'r',
  Punct = 'p',
  Reset = 'x',
  More = 'm'
};

// 回复里的动作，按顺序执行
enum Act : uint8_t { Commit = 'C', Forward = 'F' };

struct Request {
  uint8_t type;
  uint32_t key = 0;
  std::string text;
}; // key: Select 的序号；Punct 的原键；其余为“没有组词时原样转发”的 keysym

struct Action {
  uint8_t type;
  uint32_t key = 0;
  std::string text;
};

struct Reply {
  std::vector<Action> actions;
  std::string preedit, raw, text; // raw：打过的字母；text：按回车会上屏的内容
  std::vector<std::string> cands;
  bool more = false;
};

struct W {
  std::string b;

  void u8(uint8_t v) { b.push_back((char)v); }

  void u32(uint32_t v) { b.append((char *)&v, 4); }

  void s(const std::string &v) {
    u32(v.size());
    b += v;
  }

  std::string frame() const {
    uint32_t n = b.size();
    return std::string((char *)&n, 4) + b;
  }
};

struct R {
  const char *p, *e;
  bool ok = true;

  R(const std::string &s) : p(s.data()), e(p + s.size()) {}

  bool need(size_t n) {
    if ((size_t)(e - p) < n) ok = false;
    return ok;
  }

  uint8_t u8() { return need(1) ? *p++ : 0; }

  uint32_t u32() {
    uint32_t v = 0;
    if (need(4)) memcpy(&v, p, 4), p += 4;
    return v;
  }

  std::string s() {
    uint32_t n = u32();
    if (!need(n)) return {};
    std::string v(p, n);
    p += n;
    return v;
  }
};

inline std::string enc(const Request &q) {
  W w;
  w.u8(q.type);
  w.u32(q.key);
  w.s(q.text);
  return w.frame();
}

inline bool dec(const std::string &b, Request &q) {
  R r(b);
  q.type = r.u8();
  q.key = r.u32();
  q.text = r.s();
  return r.ok;
}

inline std::string enc(const Reply &q) {
  W w;
  w.u32(q.actions.size());
  for (auto &a : q.actions) w.u8(a.type), w.u32(a.key), w.s(a.text);
  w.s(q.preedit);
  w.s(q.raw);
  w.s(q.text);
  w.u8(q.more);
  w.u32(q.cands.size());
  for (auto &c : q.cands) w.s(c);
  return w.frame();
}

inline bool dec(const std::string &b, Reply &q) {
  R r(b);
  for (uint32_t n = r.u32(); n && r.ok; n--) {
    Action a;
    a.type = r.u8();
    a.key = r.u32();
    a.text = r.s();
    q.actions.push_back(a);
  }
  q.preedit = r.s();
  q.raw = r.s();
  q.text = r.s();
  q.more = r.u8();
  for (uint32_t n = r.u32(); n && r.ok; n--) q.cands.push_back(r.s());
  return r.ok;
}
} // namespace proto
