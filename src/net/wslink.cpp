#include "wslink.h"
#include <atomic>
#include <curl/curl.h>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <poll.h>
#include <sys/eventfd.h>
#include <thread>
#include <unistd.h>

using Str = std::string;
using Headers = std::map<Str, Str>;

// 与官方库的虚表顺序一致（wcwss::Callback），只用到前三个
struct Profile {
  char pod[64]{};
  Str s;
  char pad[64]{};
};

struct Callback {
  virtual ~Callback();
  virtual void on_open(const Str &group, unsigned id, bool ok, const Headers &h, int status, const Str &msg,
                       const Profile &) = 0;
  virtual void on_message(const Str &group, unsigned id, const char *d, unsigned long n, bool binary) = 0;
  virtual void on_close(const Str &group, unsigned id, int code, const Str &reason) = 0;
};

extern "C" void wxnative_set_ws(int (*connect)(void *, void *, void *, void *, void *, void *, void *,
                                               void *),
                                int (*send)(void *, unsigned, void *, size_t, int, int),
                                int (*close)(void *, unsigned, int, void *));

namespace {
constexpr size_t kMaxMessage = 64 << 20;
Str g_proxy;

CURL *request(const Str &url, const char *scheme) {
  static std::once_flag once;
  std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
  CURL *c = curl_easy_init();
  curl_easy_setopt(c, CURLOPT_URL, url.c_str());
  curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, scheme);
  curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 10L);
  if (!g_proxy.empty()) curl_easy_setopt(c, CURLOPT_PROXY, g_proxy.c_str());
  return c;
}

struct Conn {
  std::shared_ptr<Callback> cb;
  Str group, url;
  unsigned id = 0;
  Headers headers, reply;
  std::mutex mu; // 保护 out、closing
  std::deque<std::pair<Str, bool>> out;
  bool closing = false;
  int wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);

  ~Conn() { close(wake); }

  void kick() {
    uint64_t v = 1;
    (void)!write(wake, &v, 8);
  }

  static size_t on_header(char *d, size_t, size_t n, void *me) {
    Str l(d, n);
    if (size_t i = l.find(':'); i != Str::npos) {
      size_t a = l.find_first_not_of(' ', i + 1), b = l.find_last_not_of("\r\n ");
      ((Conn *)me)->reply[l.substr(0, i)] = a <= b && b != Str::npos ? l.substr(a, b - a + 1) : "";
    }
    return n;
  }

  // 整个连接都在自己的线程里：curl 句柄不能跨线程用，发送方只往队列里放
  void run() {
    CURL *c = request(url, "wss");
    curl_slist *h = nullptr;
    for (auto &[k, v] : headers) h = curl_slist_append(h, (k + ": " + v).c_str());
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, h);
    curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(c, CURLOPT_HEADERDATA, this);
    curl_easy_setopt(c, CURLOPT_SUPPRESS_CONNECT_HEADERS, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECT_ONLY, 2L);
    CURLcode r = curl_easy_perform(c);
    long status = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    int code = 1006;
    Str why = r ? curl_easy_strerror(r) : "";
    cb->on_open(group, id, !r, reply, status, why, Profile{});
    if (!r) pump(c, code, why);
    forget(id);
    cb->on_close(group, id, code, why);
    curl_easy_cleanup(c);
    curl_slist_free_all(h);
  }

  void pump(CURL *c, int &code, Str &why) {
    curl_socket_t fd = -1;
    curl_easy_getinfo(c, CURLINFO_ACTIVESOCKET, &fd);
    static thread_local char buf[65536];
    for (Str msg;;) {
      size_t n = 0;
      const curl_ws_frame *f = nullptr;
      CURLcode r = curl_ws_recv(c, buf, sizeof buf, &n, &f);
      if (r == CURLE_OK && f->flags & (CURLWS_PING | CURLWS_PONG)) continue;
      if (r == CURLE_OK) {
        msg.append(buf, n);
        if (f->flags & CURLWS_CLOSE) {
          code = 1000, why = "closed by server";
          return;
        }
        if (msg.size() > kMaxMessage) {
          code = 1009, why = "message too large";
          return;
        }
        if (f->bytesleft || f->flags & CURLWS_CONT) continue;
        cb->on_message(group, id, msg.data(), msg.size(), f->flags & CURLWS_BINARY);
        msg.clear();
        continue;
      }
      if (r != CURLE_AGAIN) {
        why = curl_easy_strerror(r);
        return;
      }
      std::pair<Str, bool> item;
      {
        std::lock_guard g(mu);
        if (!out.empty())
          item = std::move(out.front()), out.pop_front();
        else if (closing) {
          code = 1000, why = "closed";
          return;
        }
      }
      if (!item.first.empty()) {
        if ((r = send(c, fd, item.first, item.second))) {
          why = curl_easy_strerror(r);
          return;
        }
        continue;
      }
      pollfd p[2] = {{fd, POLLIN, 0}, {wake, POLLIN, 0}};
      poll(p, 2, 30000);
      if (p[1].revents) {
        uint64_t v;
        (void)!read(wake, &v, 8);
      }
    }
  }

  static CURLcode send(CURL *c, int fd, const Str &d, bool binary) {
    for (size_t at = 0; at < d.size();) {
      size_t n = 0;
      CURLcode r = curl_ws_send(c, d.data() + at, d.size() - at, &n, 0, binary ? CURLWS_BINARY : CURLWS_TEXT);
      at += n;
      if (r == CURLE_AGAIN) {
        pollfd p{fd, POLLOUT, 0};
        if (poll(&p, 1, 15000) <= 0) return CURLE_OPERATION_TIMEDOUT;
      } else if (r)
        return r;
    }
    return CURLE_OK;
  }

  static std::shared_ptr<Conn> find(unsigned id) {
    std::lock_guard g(all_mu);
    auto i = all.find(id);
    return i == all.end() ? nullptr : i->second;
  }

  static void forget(unsigned id) {
    std::lock_guard g(all_mu);
    all.erase(id);
  }

  static inline std::mutex all_mu;
  static inline auto &all = *new std::map<unsigned, std::shared_ptr<Conn>>; // 不析构：退出时线程可能还在用
};

int ws_connect(void *cb, void *group, void *id, void *url, void *headers, void *, void *, void *) {
  static std::atomic<unsigned> next{1};
  auto c = std::make_shared<Conn>();
  c->cb = *(std::shared_ptr<Callback> *)cb;
  c->group = *(Str *)group;
  c->url = *(Str *)url;
  c->headers = *(Headers *)headers;
  *(unsigned *)id = c->id = next++;
  {
    std::lock_guard g(Conn::all_mu);
    Conn::all[c->id] = c;
  }
  std::thread([c] { c->run(); }).detach();
  return 0;
}

int ws_send(void *, unsigned id, void *d, size_t n, int binary, int) {
  auto c = Conn::find(id);
  if (!c) return -1;
  {
    std::lock_guard g(c->mu);
    c->out.emplace_back(Str((char *)d, n), binary);
  }
  c->kick();
  return 0;
}

int ws_close(void *, unsigned id, int, void *) {
  if (auto c = Conn::find(id)) {
    {
      std::lock_guard g(c->mu);
      c->closing = true;
    }
    c->kick();
  }
  return 0;
}
} // namespace

void wslink::install(const Str &proxy) {
  g_proxy = proxy;
  wxnative_set_ws(ws_connect, ws_send, ws_close);
}

bool wslink::https(const Str &url, const Str *put, Str &body, size_t max) {
  CURL *c = request(url, "https");
  curl_slist *h = curl_slist_append(nullptr, "Content-Type: application/octet-stream");
  h = curl_slist_append(h, "Expect:");
  curl_easy_setopt(c, CURLOPT_HTTPHEADER, h);
  curl_easy_setopt(c, CURLOPT_TIMEOUT, 120L);
  curl_easy_setopt(c, CURLOPT_FAILONERROR, 1L);
  if (put) {
    curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)put->size());
    curl_easy_setopt(c, CURLOPT_POSTFIELDS, put->data());
    curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, "PUT");
  }

  struct Sink {
    Str &b;
    size_t max;
  } sink{body, max};

  body.clear();
  curl_easy_setopt(c, CURLOPT_WRITEDATA, &sink);
  curl_easy_setopt(
      c, CURLOPT_WRITEFUNCTION, +[](char *d, size_t, size_t n, void *p) -> size_t {
        auto *s = (Sink *)p;
        if (s->b.size() + n > s->max) return 0;
        s->b.append(d, n);
        return n;
      });
  CURLcode r = curl_easy_perform(c);
  long status = 0;
  curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
  bool ok = !r && status / 100 == 2;
  if (!ok) {
    fprintf(stderr, "[wxnet] HTTPS：%s（%ld）\n", curl_easy_strerror(r), status); // 不写地址，里面有签名
  }
  curl_easy_cleanup(c);
  curl_slist_free_all(h);
  return ok;
}
