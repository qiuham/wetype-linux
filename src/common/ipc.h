// 本机进程间通信的小工具：整块收发、$XDG_RUNTIME_DIR 下的套接字
#pragma once
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace ipc {
inline std::string hex(const std::string &s) {
  static const char *d = "0123456789abcdef";
  std::string o;
  for (unsigned char c : s) o += d[c >> 4], o += d[c & 15];
  return o;
}

inline std::string unhex(const std::string &s) {
  auto v = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 0; };
  std::string o;
  for (size_t i = 0; i + 1 < s.size(); i += 2) o += (char)(v(s[i]) << 4 | v(s[i + 1]));
  return o;
}

inline bool full(int fd, void *b, size_t n, bool out) {
  for (char *p = (char *)b; n;) {
    ssize_t k = out ? ::send(fd, p, n, MSG_NOSIGNAL) : ::read(fd, p, n);
    if (k <= 0) {
      if (k < 0 && errno == EINTR) continue;
      return false;
    }
    p += k, n -= k;
  }
  return true;
}

inline bool put(int fd, const std::string &s) { return full(fd, (void *)s.data(), s.size(), true); }

inline int open(const char *name, bool listen) {
  const char *r = getenv("XDG_RUNTIME_DIR");
  std::string p =
      r && *r ? std::string(r) + "/" + name : "/tmp/wetype-" + std::to_string(getuid()) + "-" + name;
  sockaddr_un a{};
  a.sun_family = AF_UNIX;
  if (p.size() >= sizeof a.sun_path) return -1;
  strcpy(a.sun_path, p.c_str());
  int f = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (!listen) return ::connect(f, (sockaddr *)&a, sizeof a) ? (::close(f), -1) : f;
  ::unlink(p.c_str());
  mode_t m = ::umask(0077);
  bool ok = !::bind(f, (sockaddr *)&a, sizeof a) && !::listen(f, 8);
  ::umask(m);
  return ok ? f : (::close(f), -1);
}

inline int accept(int fd) {
  int c = ::accept4(fd, nullptr, nullptr, SOCK_CLOEXEC);
  ucred u{};
  socklen_t n = sizeof u;
  if (c >= 0 && (::getsockopt(c, SOL_SOCKET, SO_PEERCRED, &u, &n) || u.uid != ::getuid())) ::close(c), c = -1;
  return c;
} // 只接受同一个用户
} // namespace ipc
