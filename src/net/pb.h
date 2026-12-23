// 最小的 protobuf 读写：字段编号见 messages.proto（由 protos.py 从官方程序读出）
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

struct Pb {
  std::string b;

  static std::string vi(uint64_t v) {
    std::string o;
    do {
      o += (char)((v & 127) | (v > 127 ? 128 : 0));
      v >>= 7;
    } while (v);
    return o;
  }

  Pb &n(int f, uint64_t v) {
    if (v) b += vi(f << 3) + vi(v);
    return *this;
  }

  Pb &s(int f, std::string_view v) {
    if (!v.empty()) (b += vi(f << 3 | 2) + vi(v.size())).append(v);
    return *this;
  }

  Pb &m(int f, const Pb &v) {
    b += vi(f << 3 | 2) + vi(v.b.size()) + v.b;
    return *this;
  }
};

struct PbIn {
  struct F {
    int id;
    uint64_t n;
    std::string_view s;
  };

  std::vector<F> f;
  bool ok = true;

  explicit PbIn(std::string_view d) {
    size_t i = 0;
    auto vi = [&] {
      uint64_t v = 0;
      for (int k = 0; k < 70; k += 7) {
        if (i >= d.size()) {
          ok = false;
          return v;
        }
        unsigned char c = d[i++];
        v |= (uint64_t)(c & 127) << k;
        if (c < 128) break;
      }
      return v;
    };
    while (ok && i < d.size()) {
      uint64_t t = vi();
      F x{(int)(t >> 3), 0, {}};
      size_t len = 0;
      switch (t & 7) {
      case 0: x.n = vi(); break;
      case 1: len = 8; break;
      case 5: len = 4; break;
      case 2: len = vi(); break;
      default: ok = false;
      }
      if (!ok || len > d.size() - i) {
        ok = false;
        break;
      }
      x.s = d.substr(i, len);
      i += len;
      f.push_back(x);
    }
  }

  uint64_t n(int id) const {
    for (auto &x : f)
      if (x.id == id) return x.n;
    return 0;
  }

  std::string_view s(int id) const {
    for (auto &x : f)
      if (x.id == id) return x.s;
    return {};
  }

  bool has(int id) const {
    for (auto &x : f)
      if (x.id == id) return true;
    return false;
  }
};
