// 上屏文字的小规则：括号配对、中文与英文/数字之间加空格。规则和对照表与官方 Mac
// 版一致；不依赖任何输入法框架。
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace text {
inline std::vector<uint32_t> decode(std::string_view s) {
  std::vector<uint32_t> o;
  for (size_t i = 0; i < s.size();) {
    unsigned char c = s[i];
    int n = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
    uint32_t u = n == 1 ? c : c & (0x7f >> n);
    for (int k = 1; k < n && i + k < s.size(); k++) u = u << 6 | (s[i + k] & 0x3f);
    o.push_back(u);
    i += n;
  }
  return o;
}

inline void append(std::string &o, uint32_t u) {
  if (u < 0x80) {
    o += (char)u;
    return;
  }
  int n = u < 0x800 ? 2 : u < 0x10000 ? 3 : 4;
  o += (char)((0xf00 >> n) | (u >> 6 * (n - 1)));
  for (int k = n - 2; k >= 0; k--) o += (char)(0x80 | (u >> 6 * k & 0x3f));
}

inline bool digit(uint32_t c) { return c >= '0' && c <= '9'; }

inline bool letter(uint32_t c) { return (c | 32) >= 'a' && (c | 32) <= 'z'; }

// 左括号对应的右括号，不是左括号则为 0
inline uint32_t closing(uint32_t open) {
  static const std::vector<uint32_t> t = decode("（）【】「」［］《》〔〕〖〗『』＜＞(){}«»<>❮❯﹝﹞[]‹›〈〉");
  for (size_t i = 0; i < t.size(); i += 2)
    if (t[i] == open) return t[i + 1];
  return 0;
}

// 相邻两个字之间要不要加空格
inline bool spaced(uint32_t a, uint32_t b, bool english, bool number) {
  auto kind = [](uint32_t c) {
    if (letter(c)) return 1;
    if (digit(c) || std::u32string_view(U"%‰°℉′″℃").find(c) != std::u32string_view::npos) return 2;
    return c >= 0x4e00 && c <= 0x9fa5 ? 3 : 0;
  };
  int x = kind(a), y = kind(b);
  if (x == 3) std::swap(x, y);
  return y == 3 && ((x == 1 && english) || (x == 2 && number));
}

// before：光标前的那个字，0 = 不知道
inline std::string space(uint32_t before, const std::string &s, bool english, bool number) {
  if (!english && !number) return s;
  std::string o;
  for (uint32_t c : decode(s)) {
    if (spaced(before, c, english, number)) o += ' ';
    append(o, c);
    before = c;
  }
  return o;
}
} // namespace text
