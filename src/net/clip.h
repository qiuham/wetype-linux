// X11 剪贴板：XFIXES 通知变化，自己读取和提供选区（大内容走 INCR 分段）。
#pragma once
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace clip {
constexpr size_t kMax = 20 << 20;

struct Content {
  enum { Skip, Text, Image } kind = Skip;

  std::string data;
}; // Skip：密码、文件、太大、不支持

bool start(std::function<void()> changed); // changed 在剪贴板线程里调用；不含自己写入引起的变化
Content read(bool images);                 // 其他线程调用，最多等几秒
bool write_text(const std::string &t);
bool write_image(const std::string &mime, const std::string &d);
const char *image_mime(std::string_view d);
} // namespace clip
