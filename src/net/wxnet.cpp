// wxnet：多端同步服务。联网、登录、加密都由官方代码完成，这里只编排流程：
// 关联设备、剪贴板、常用语，替引擎转发个人词库同步，以及下载官方词库更新。
// 由输入法插件启动，经 fd 3 按行对话。收：pair、unpair。发：online 0|1、peers 名字<制表符>名字、code 匹配码
// 分钟、msg 提示
#include "clip.h"
#include "ipc.h"
#include "pb.h"
#include "wslink.h"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <map>
#include <mutex>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <optional>
#include <set>
#include <sstream>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Str = std::string;
using View = std::string_view;
namespace fs = std::filesystem;

// ---------- 官方联网接口 ----------
struct Device {
  int platform;
  const char *app_ver, *model, *channel, *code, *token, *system_ver;
  unsigned char package;
};

struct NetConfig {
  int log;
  void (*log_cb)(int, const char *);
  const char *dir;
  int scene;
  const char *uin;
  bool debug;
  Device *dev;
  bool r38, need_uin;
  const char *uuid;
  char tail[64];
};

struct Option {
  unsigned timeout_ms;
  bool a, b;
  unsigned c;
  bool d;
};

static_assert(offsetof(NetConfig, dir) == 0x10 && offsetof(NetConfig, uin) == 0x20 &&
              offsetof(NetConfig, dev) == 0x30 && offsetof(NetConfig, uuid) == 0x40 && sizeof(Option) == 16);
using Done = void (*)(void *, int task, int err, const char *, unsigned, const char *, unsigned, const char *,
                      unsigned, const char *, unsigned);
extern "C" {
void *create_net_api_context();
int net_initialize_get_uin(void *, NetConfig *, void *, bool, void (*login)(void *, int, bool, uint64_t),
                           void (*push)(int, const char *, unsigned), void (*conn)(bool), void (*)());
void net_perform_init_action(void *);
int net_reset_uin(void *, const char *);
int net_start_task_with_option_v2(void *, int, int, const char *, unsigned, Option *, void *, Done);
bool net_start_receive_notify_ws(void *);
void net_generate_device_code_v2(int, const char *, unsigned, char *, size_t *);
const char *wxime_get_version();
}

// ---------- 小工具 ----------
constexpr int kPlatform = 5, kSync = 4814;
constexpr size_t kMaxBlob = 64 << 20;

template <class... A> static void log(const char *f, A... a) {
  char b[512];
  snprintf(b, sizeof b, f, a...);
  fprintf(stderr, "[wxnet] %s\n", b);
}

static Str env(const char *k, const Str &def = "") {
  const char *v = getenv(k);
  return v && *v ? v : def;
}

static Str data_root() { return env("XDG_DATA_HOME", env("HOME") + "/.local/share") + "/wetype-linux/"; }

static Str data_path(const Str &n) { return data_root() + "net/" + n; }

static Str read_file(const Str &p) {
  std::ifstream f(p, std::ios::binary);
  return {std::istreambuf_iterator<char>(f), {}};
}

static bool write_file(const Str &p, const Str &d) { // 先写临时文件再改名，不会留下半个文件
  {
    std::ofstream f(p + ".tmp", std::ios::binary | std::ios::trunc);
    if (!f.write(d.data(), d.size()).flush()) {
      unlink((p + ".tmp").c_str());
      return false;
    }
  }

  return !rename((p + ".tmp").c_str(), p.c_str());
}

static std::map<Str, Str> key_values(const Str &text) {
  std::map<Str, Str> m;
  for (size_t a = 0; a < text.size();) {
    size_t e = std::min(text.find('\n', a), text.size());
    Str l = text.substr(a, e - a);
    if (size_t i = l.find('='); i != Str::npos && l[0] != '#') m[l.substr(0, i)] = l.substr(i + 1);
    a = e + 1;
  }
  return m;
}

static Str random_bytes(int n) {
  Str s(n, 0);
  RAND_bytes((unsigned char *)s.data(), n);
  return s;
}

static Str hex(View d) {
  Str o;
  char b[3];
  for (unsigned char c : d) snprintf(b, 3, "%02x", c), o += b;
  return o;
}

static Str md5(View d) {
  unsigned char m[EVP_MAX_MD_SIZE];
  unsigned n = 0;
  EVP_Digest(d.data(), d.size(), m, &n, EVP_md5(), nullptr);
  return hex({(char *)m, n});
}

static uint64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

struct Config {
  bool sync = false, clipboard = false, images = false, dict = false, words = false; // sync 关着就只更新官方词库
  Str name = "Linux", proxy;
};

static Config cfg;

static void tell(const Str &l) {
  static std::mutex mu;
  std::lock_guard g(mu);
  ipc::put(3, l + "\n");
}

// 主线程的任务队列：官方回调、剪贴板通知都只往这里放，状态只在主线程改
struct Queue {
  std::mutex mu;
  std::condition_variable cv;
  std::deque<std::function<void()>> q;

  void post(std::function<void()> f) {
    {
      std::lock_guard g(mu);
      q.push_back(std::move(f));
    }
    cv.notify_one();
  }

  void run_until(Clock::time_point t) {
    for (std::unique_lock l(mu); cv.wait_until(l, t, [&] { return !q.empty(); });) {
      auto f = std::move(q.front());
      q.pop_front();
      l.unlock();
      f();
      l.lock();
    }
  }
};

static Queue &jobs = *new Queue;

// ---------- 登录和请求 ----------
namespace net {
static void *ctx;
static std::atomic<uint64_t> uin{0};
static std::atomic<bool> online{false}, ready{false};
static std::mutex mu;
static std::condition_variable cv;
static int logins, login_err;
static Str app_ver, saved_uin; // saved_uin：上次保存的身份，沿用期间必须一致
static void on_push(int type, const char *d, unsigned n), on_connect(bool on);

using Reply = std::function<void(int err, Str body)>;

static void async(int cmd, int sub, const Str &body, unsigned ms, Reply f) {
  Option o{ms};
  net_start_task_with_option_v2(ctx, cmd, sub, body.data(), body.size(), &o, new Reply(std::move(f)),
                                [](void *u, int, int err, const char *d, unsigned n, const char *, unsigned,
                                   const char *, unsigned, const char *, unsigned) {
                                  std::unique_ptr<Reply> f((Reply *)u);
                                  (*f)(err, Str(d ? d : "", d ? n : 0));
                                });
}

static std::optional<Str> call(int cmd, int sub, const Pb &m, unsigned ms = 10000) {
  auto p = std::make_shared<std::promise<std::optional<Str>>>();
  auto r = p->get_future();
  async(cmd, sub, m.b, ms, [=](int err, Str b) {
    if (err) log("请求 %d/%d 失败：%d", cmd, sub, err);
    p->set_value(err ? std::nullopt : std::optional(std::move(b)));
  });
  if (r.wait_for(std::chrono::milliseconds(ms) + 5s) != std::future_status::ready) return std::nullopt;
  return r.get();
}

static std::optional<Str> sync(int sub, const Pb &m) { return call(kSync, sub, m); }

static Pb me() { return Pb().n(1, uin).n(2, kPlatform); }

static Pb device() { return Pb().s(1, cfg.name).n(2, kPlatform).s(4, app_ver); } // 不支持传文件，第 5 项不填

static bool subscribe() { return online = sync(1, Pb()) && call(8074, 1, Pb()); } // 心跳、订阅推送

static bool wait_login(int seen, std::chrono::seconds t) {
  std::unique_lock l(mu);
  return cv.wait_for(l, t, [&] { return logins > seen; }) && !login_err;
}

static int login_count() {
  std::lock_guard g(mu);
  return logins;
}

static bool login() {
  bool fresh = !uin;
  int n = login_count();
  net_perform_init_action(ctx);
  if (!wait_login(n, 25s) || !uin) return false;
  if (fresh) { // 第一次运行才领 uin，领到后要带着它再握手一次；沿用旧 uin 时再来一次反而会打断连接
    n = login_count();
    net_reset_uin(ctx, std::to_string(uin).c_str());
    wait_login(n, 5s);
  }
  if (!cfg.sync) return true; // 只更新官方词库，不收推送
  if (!subscribe()) return false;
  net_start_receive_notify_ws(ctx);
  return true;
}

static bool start(const Str &dir) {
  static Str code, uuid, state = data_path("state");
  fs::create_directories(state);
  app_ver = read_file(dir + "/app_version");
  std::erase(app_ver, '\n');
  if (app_ver.empty()) {
    log("缺少 app_version");
    return false;
  }
  Str dev_path = data_path("device");
  std::error_code ec;
  bool exists = fs::exists(dev_path, ec);
  if (ec) {
    log("读不到身份文件目录");
    return false;
  }
  auto id = key_values(read_file(dev_path));
  code = id["code"], uuid = id["uuid"], saved_uin = id["uin"]; // 关联认的是 uin，必须一直沿用
  uin = strtoull(saved_uin.c_str(), nullptr, 10);
  if (exists) { // 已有身份文件读不出来/不完整：保留原文件，不另起身份覆盖
    if (!uin || code.empty() || uuid.empty()) {
      log("身份文件有问题，不覆盖原文件");
      return false;
    }
  } else if (code.empty()) {
    saved_uin.clear();
    char b[256]{};
    size_t n = sizeof b;
    net_generate_device_code_v2(kPlatform, "Mac142", 6, b, &n);
    code = b;
    uuid = read_file("/proc/sys/kernel/random/uuid");
    std::erase(uuid, '\n');
  }
  static Device dev{kPlatform, app_ver.c_str(), "Mac14,2", "", code.c_str(), "", "14.5.0", 3};
  static NetConfig c{};
  c.log = 1;
  c.log_cb = [](int lv, const char *m) {
    if (getenv("WXNET_LOG")) fprintf(stderr, "[官方 %d] %s\n", lv, m);
  };
  c.dir = state.c_str();
  c.scene = 2;
  c.uin = saved_uin.c_str();
  c.dev = &dev;
  c.need_uin = saved_uin.empty();
  c.uuid = uuid.c_str();
  ctx = create_net_api_context();
  net_initialize_get_uin(
      ctx, &c, nullptr, false,
      [](void *, int err, bool, uint64_t u) {
        std::lock_guard g(mu);
        login_err = err;
        if (!err && u) uin = u;
        logins++;
        cv.notify_all();
      },
      on_push, on_connect, [] {});
  if (!login()) return false;
  if (!saved_uin.empty() && uin != strtoull(saved_uin.c_str(), nullptr, 10)) {
    log("服务器返回的身份和已保存的不一致");
    return false;
  }
  return write_file(dev_path, "code=" + code + "\nuuid=" + uuid + "\nuin=" + std::to_string(uin) + "\n");
}
} // namespace net

// ---------- 同步组 ----------
struct Peer {
  uint64_t uin;
  Str name;
};

struct Group {
  uint64_t id = 0;
  std::vector<Peer> peers;
  Str my_name;
};

static std::mutex group_mu;
static Group shared_group; // 命令线程也要看

static Group group() {
  std::lock_guard g(group_mu);
  return shared_group;
}

enum Filter { Devices = 1, Clip = 2, Phrases = 4 };

static std::optional<Str> fetch(int filter) {
  auto r = net::sync(34, net::me().n(3, filter));
  if (!r) return r;
  PbIn m(*r);
  uint64_t e = m.n(2);
  return e && e != 10020 ? std::nullopt : std::optional(Str(m.s(1)));
} // 10020：没有同步组

static bool refresh_group() {
  auto r = fetch(Devices);
  if (!r) return false;
  PbIn m(*r);
  Group g;
  g.id = m.n(1);
  for (auto &f : m.f)
    if (f.id == 2) {
      PbIn b(f.s);
      Str n(PbIn(b.s(2)).s(1));
      for (char &c : n)
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
      if (b.n(1) == net::uin)
        g.my_name = n;
      else
        g.peers.push_back({b.n(1), n});
    }
  if (g.peers.empty()) g.id = 0;
  Str l = "peers ";
  for (auto &p : g.peers) l += (l.size() > 6 ? "\t" : "") + p.name;
  static Str told;
  if (l != told) tell(told = l);
  std::lock_guard k(group_mu);
  shared_group = std::move(g);
  return true;
}

// ---------- 剪贴板 ----------
static bool trusted(const Str &url) { // 只跟腾讯云存储和 qq.com 打交道，别人推来的其他地址一律不下载
  if (!url.starts_with("https://")) return false;
  Str host = url.substr(8, url.find_first_of("/?#", 8) - 8);
  return host.find_first_of("@:\\") == Str::npos &&
         (host.ends_with(".myqcloud.com") || host.ends_with(".qq.com"));
}

static Str aes_ctr(const Str &d, const Str &key) {
  Str o(d.size(), 0);
  int n = 0;
  auto k = (const unsigned char *)key.data();
  auto *c = EVP_CIPHER_CTX_new();
  EVP_EncryptInit_ex(c, EVP_aes_128_ctr(), nullptr, k, k);
  EVP_EncryptUpdate(c, (unsigned char *)o.data(), &n, (const unsigned char *)d.data(), d.size());
  EVP_CIPHER_CTX_free(c);
  return o;
}

static Str json_get(const Str &j, const Str &key) { // 只取 {"key":"value"} 这种一层的字符串
  size_t i = j.find("\"" + key + "\"");
  if (i == Str::npos || (i = j.find(':', i)) == Str::npos || (i = j.find('"', i)) == Str::npos) return "";
  Str o;
  for (i++; i < j.size() && j[i] != '"'; i++) {
    if (j[i] != '\\')
      o += j[i];
    else if (++i < j.size()) {
      if (j[i] == 'u')
        o += (char)strtol(j.substr(i + 1, 4).c_str(), nullptr, 16), i += 4;
      else
        o += j[i];
    }
  }
  return o;
}

// 图片和长文字：加密后放腾讯云存储，消息里只带密钥和地址
static std::optional<Str> upload(const Str &d) {
  auto r = net::sync(60, Pb().n(1, 1).n(3, 2));
  if (!r) return std::nullopt;
  PbIn t(*r);
  Str url(t.s(5)), obj(t.s(7)), key = random_bytes(16), b64(25, 0), none;
  if (obj.empty()) obj = "https://" + Str(t.s(1)) + ".cos." + Str(t.s(3)) + ".myqcloud.com/" + Str(t.s(2));
  if (uint64_t kb = t.n(6); kb && d.size() > kb << 10) {
    log("内容超过服务器上限 %llu KB", (unsigned long long)kb);
    return std::nullopt;
  }
  Str body = aes_ctr(d, key);
  if (!trusted(url) || !wslink::https(url, &body, none, 1 << 20)) {
    log("上传失败");
    return std::nullopt;
  }
  EVP_EncodeBlock((unsigned char *)b64.data(), (const unsigned char *)key.data(), 16);
  b64.resize(24);
  return "{\"version\":1,\"key\":\"" + b64 + "\",\"md5\":\"" + md5(d) + "\",\"path\":\"" + obj + "\"}";
}

static std::optional<Str> download(const Str &ref) {
  Str url = json_get(ref, "path"), sum = json_get(ref, "md5"), k = json_get(ref, "key"), key(18, 0), body;
  if (k.size() != 24 ||
      EVP_DecodeBlock((unsigned char *)key.data(), (const unsigned char *)k.data(), 24) != 18 ||
      !trusted(url) || !wslink::https(url, nullptr, body, clip::kMax)) {
    log("下载失败");
    return std::nullopt;
  }
  body = aes_ctr(body, key);
  std::transform(sum.begin(), sum.end(), sum.begin(), [](unsigned char c) { return std::tolower(c); });
  if (md5(body) != sum) {
    log("下载的内容校验不对");
    return std::nullopt;
  }
  return body;
}

namespace sync_clip {
enum Type { Text = 1, LongText = 2, ImageInline = 5, Image = 6 };

static Str last;
static std::optional<uint64_t> version;
static Clock::time_point image_echo; // last：最近一次同步过的内容，防止来回传

static Str print(const clip::Content &c) {
  return c.kind == clip::Content::Skip ? "" : (c.kind == clip::Content::Image ? "i" : "t") + md5(c.data);
}

static void changed() {
  auto g = group();
  if (!g.id) return;
  auto c = clip::read(cfg.images);
  Str p = print(c);
  if (p.empty() || p == last) return;
  if (c.kind == clip::Content::Image && Clock::now() < image_echo) {
    last = p;
    image_echo = {};
    return;
  } // 桌面剪贴板工具把刚收到的图转了格式
  bool image = c.kind == clip::Content::Image,
       big = c.data.size() > 256 << 10; // 官方也是超过 256 KB 的文字走云存储
  int type = image ? Image : big ? LongText : Text;
  auto d = image || big ? upload(c.data) : std::optional(c.data);
  if (!d) return;
  auto r = net::sync(
      36, net::me().m(3, Pb().n(2, type).s(3, *d).n(7, net::uin).s(9, hex(random_bytes(8)))).n(4, g.id));
  if (!r || PbIn(*r).n(1)) {
    log("剪贴板发送失败：%lld", r ? (long long)(int)PbIn(*r).n(1) : -1);
    return;
  }
  last = p;
  version = PbIn(*r).n(2);
  log("剪贴板发出：类型 %d，%zu 字节", type, c.data.size());
}

static void apply(const PbIn &m) {
  uint64_t v = m.n(1);
  if (version && v <= *version) return;
  auto seen = [&] { version = v; };
  if (m.n(7) == net::uin || !cfg.clipboard) return seen();
  int type = m.n(2);
  bool image = type == Image || type == ImageInline;
  clip::Content c;
  if ((type != Text && type != LongText && !image) || (image && !cfg.images)) return seen();
  Str body(m.has(6) ? m.s(6) : m.s(3)); // 发的时候放第 3 项，服务器转发时会挪到第 6 项
  std::optional<Str> d = type == Text || type == ImageInline ? std::optional(body) : download(body);
  if (!d || d->empty()) return;
  const char *mime = image ? clip::image_mime(*d) : nullptr;
  if (image && !mime) {
    log("不认识的图片格式");
    return seen();
  }
  c.kind = image ? clip::Content::Image : clip::Content::Text;
  c.data = std::move(*d);
  Str p = print(c);
  if (p == last) return seen();
  if (!(image ? clip::write_image(mime, c.data) : clip::write_text(c.data))) {
    log("写剪贴板失败");
    return;
  }
  if (image) image_echo = Clock::now() + 1s;
  seen();
  last = p;
  log("剪贴板收到：类型 %d，%zu 字节", type, c.data.size());
}

static void reset() { // 换组后版本号、去重状态重新算，不把旧组的内容带过去
  version.reset();
  image_echo = {};
  last = print(clip::read(cfg.images));
}

// 断线期间错过的那条补上；刚启动时只记下版本，不拿旧内容覆盖本机
static void pull() {
  if (!cfg.clipboard || !group().id) return;
  auto g = fetch(Clip);
  if (!g) return;
  PbIn m(*g);
  PbIn c(m.s(3));
  if (!version)
    version = c.n(1);
  else if (m.has(3))
    apply(c);
}
} // namespace sync_clip

// ---------- 个人词库、常用语：由引擎自己同步，这里告诉它同步组，并转发它的请求 ----------
static Clock::time_point dict_at = Clock::now() - 1h; // 上次成功通知引擎的时间

static void sync_dict() {
  if (!cfg.dict) return;
  uint64_t m[2] = {group().id, 0};
  if (m[0])
    if (auto g = fetch(Phrases)) m[1] = PbIn(PbIn(*g).s(4)).n(1);
  int f = ipc::open("wetype-engine.sock", false);
  if (f < 0) return; // 引擎没在跑，下次心跳再试
  timeval tv{5, 0};
  setsockopt(f, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  char ok = 0;
  if (ipc::full(f, m, 16, true) && ipc::full(f, &ok, 1, false) && ok) dict_at = Clock::now();
  close(f);
}

static bool allowed(int cmd, int sub) { // 只放行词库同步要用的；上屏内容、日志类上报到不了这里以外的任何地方
  static const std::set<int> dict{34, 37, 41, 42, 43, 44, 45, 46, 47, 48, 49, 60};
  return cmd == kSync && cfg.dict && group().id && dict.count(sub);
}

static void serve_engine(int fd) {
  auto f = std::shared_ptr<int>(new int(fd), [](int *p) {
    close(*p);
    delete p;
  });
  auto mu = std::make_shared<std::mutex>();
  auto reply = [=](uint32_t task, int err, Str b) {
    uint32_t h[3] = {8 + (uint32_t)b.size(), task, (uint32_t)err};
    b.insert(0, (char *)h, 12);
    std::lock_guard g(*mu);
    ipc::full(*f, b.data(), b.size(), true);
  };
  for (uint32_t h[5]; ipc::full(fd, h, 20, false) && h[0] >= 16 && h[0] <= kMaxBlob;) {
    Str b(h[0] - 16, 0);
    if (!ipc::full(fd, b.data(), b.size(), false)) break;
    uint32_t task = h[1];
    int cmd = h[2], sub = h[3];
    if ((cmd == -100 || cmd == -101) && cfg.dict && group().id)
      std::thread([=] { // 引擎的文件上传 / 下载：地址 \0 本地路径
        size_t z = b.find('\0');
        Str url = b.substr(0, z), path = z == Str::npos ? "" : b.substr(z + 1), out;
        bool ok = trusted(url) && !path.empty();
        if (ok && cmd == -100) {
          Str d = read_file(path);
          ok = !d.empty() && wslink::https(url, &d, out, 1 << 20);
        } else if (ok)
          ok = wslink::https(url, nullptr, out, kMaxBlob) && write_file(path, out);
        log("词库文件%s%s", cmd == -100 ? "上传" : "下载", ok ? "完成" : "失败");
        reply(task, ok ? 0 : -1, "");
      })
          .detach();
    else if (net::online && allowed(cmd, sub))
      net::async(cmd, sub, b, std::clamp(h[4], 1000u, 60000u), [=](int err, Str r) {
        log("引擎请求 %d/%d：%d，%zu 字节", cmd, sub, err, r.size());
        reply(task, err, std::move(r));
      });
    else
      reply(task, -3, "");
  }
}

// ---------- 官方词库（新词、热词）：每天问一次，有新的就下载；引擎发现清单变了会在空闲时换上 ----------
namespace words {
constexpr int kMac = 4, kPlain = 32, kPackVer = 15; // 设备类型；只要不压缩的词包；官方程序里的 cellDictVersion

// packs/list：第一行是引擎版本，之后每行一个词包“类型 版本 md5 名字”，文件名就是 md5。
// packs/bad：引擎加载时反复出事的那份清单，同一版引擎一周内不再用里面的文件
struct Pack {
  uint64_t type, ver;
  Str md5;
};

static bool made_of(View s, const char *chars) { return !s.empty() && s.find_first_not_of(chars) == View::npos; }

static bool fresh(const Str &p, std::chrono::hours t) { // 时钟往回拨过的不算
  std::error_code ec;
  auto age = fs::file_time_type::clock::now() - fs::last_write_time(p, ec);
  return !ec && age >= 0s && age < t;
}

static Str dir() { return data_root() + "packs/"; }

static bool due() { // 每天一次；没成功的话一小时后再试（tried 记上次尝试的时间）；换了引擎就全部重新问一遍
  return !fresh(dir() + "tried", 1h) &&
         !(fresh(dir() + "list", 24h) && read_file(dir() + "list").starts_with(Str(wxime_get_version()) + "\n"));
}

static bool begin() { // 先记下这次尝试再连网；记不下来（磁盘满、不可写）就不连，免得反复请求
  std::error_code ec;
  fs::create_directories(dir(), ec);
  return write_file(dir() + "tried", "");
}

static void update() {
  Str dir = words::dir(), full = wxime_get_version(); // 形如 0.45.0.weekly_release/…，请求里只要前三段
  Str ver = full.substr(0, full.find('.', full.find('.', full.find('.') + 1) + 1));
  std::error_code ec;
  std::map<Str, Pack> have;
  std::set<Str> keep{"list", "bad", "loading", "tried"};
  std::istringstream in(read_file(dir + "list"));
  Str l, n;
  if (getline(in, l) && l == full)
    for (Pack p; in >> p.type >> p.ver >> p.md5 >> n;)
      if (fs::exists(dir + p.md5, ec)) have[n] = p, keep.insert(p.md5);
  for (auto &e : fs::directory_iterator(dir, ec)) // 上次换下来的到这时才删，引擎早就不用了
    if (!keep.count(e.path().filename())) fs::remove(e.path(), ec);
  Str bad = fresh(dir + "bad", 24h * 7) ? read_file(dir + "bad") : "";
  if (!bad.starts_with(full + "\n")) bad.clear();
  Pb m;
  m.n(1, kMac).s(2, ver);
  for (auto &[n, p] : have) m.m(3, Pb().s(1, n).n(2, p.ver));
  m.n(5, kPlain).n(7, kPackVer).m(14, Pb().n(1, 1).n(2, kPackVer).s(3, ver));
  bool all = true;
  for (int sub : {5, 6}) { // 5 常规词包，6 新词热词
    auto r = net::sync(sub, m);
    if (!r) return;
    for (auto &f : PbIn(*r).f) {
      if (f.id != 1) continue;
      PbIn i(f.s);
      Str n(i.s(1)), sum(i.s(6)), url(PbIn(i.s(7)).s(1));
      if (!n.starts_with("cell_dict.") || !made_of(n, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-"))
        continue; // 基础词库随引擎更新
      if (i.n(12)) {
        have.erase(n);
        continue;
      }
      if (sum.size() != 32 || !made_of(sum, "0123456789abcdef") || i.n(3) > INT32_MAX || bad.find(sum) != Str::npos)
        continue;
      if (Str d = read_file(dir + sum); (d.empty() || md5(d) != sum) && !(trusted(url) && wslink::https(url, nullptr, d, kMaxBlob) &&
                                                           md5(d) == sum && write_file(dir + sum, d))) {
        log("词包下载失败：%s", n.c_str());
        all = false;
      } else
        have[n] = {i.n(3), i.n(2), sum};
    }
  }
  Str now = full + "\n";
  for (auto &[n, p] : have)
    now += std::to_string(p.type) + " " + std::to_string(p.ver) + " " + p.md5 + " " + n + "\n";
  bool same = now == in.str();
  if (!write_file(dir + "list", now)) return;
  if (!all) fs::last_write_time(dir + "list", fs::file_time_type::clock::now() - 24h, ec); // 一小时后再试
  log("官方词库：%zu 个词包，%s", have.size(), same ? "没有变化" : "已更新");
}

static void check() { // 下载可能很慢，不占主线程
  static std::atomic<bool> busy{false};
  if (!cfg.words || busy || !due() || !begin()) return;
  busy = true;
  std::thread([] {
    update();
    busy = false;
  }).detach();
}

// 没开多端同步：平时不连网，到时间才连上去问一次，问完就退出；插件再拉起来接着等
[[noreturn]] static void only(const Str &bin) {
  while (!due() || !begin()) std::this_thread::sleep_for(1min);
  if (net::start(bin)) update();
  _exit(0);
}
} // namespace words

// ---------- 推送 ----------
static void catch_up() {
  if (!group().id) return;
  sync_clip::pull();
}

static void check_group() {
  auto was = group().id;
  if (!refresh_group()) return;
  auto g = group();
  if (g.id == was) return;
  sync_clip::reset();
  if (!g.id) { // 解除关联：让引擎也知道不在组里了，不再放行同步请求
    log("已退出同步组");
    sync_dict();
    return;
  }
  log("已关联 %zu 台设备", g.peers.size());
  catch_up();
  sync_dict();
}

// 断线后官方代码会自己重连，这里只补上断线期间错过的
static void resume() {
  bool ok = net::subscribe();
  tell(ok ? "online 1" : "online 0");
  if (ok) check_group(), catch_up();
}

static void net::on_connect(bool on) {
  log("推送通道%s", on ? "已连接" : "断开");
  if (on && ready) jobs.post(resume);
}

static void net::on_push(int type, const char *d, unsigned n) {
  Str b(d ? d : "", d ? n : 0);
  jobs.post([type, b = std::move(b)] {
    log("推送 %d，%zu 字节", type, b.size());
    PbIn m(b);
    switch (type) {
    case 4: {
      PbIn p(m);
      if (!group().id || (p.n(1) && p.n(1) != group().id)) break; // 旧组或别的组的消息不处理
      sync_clip::apply(PbIn(p.s(2)));
      break;
    }
    case 7: sync_clip::pull(); break; // 只通知有新内容，要自己去取
    case 1:
    case 2:
    case 6:
    case 10: check_group(); break;
    default: sync_dict();
    }
  });
}

// ---------- 插件发来的命令 ----------
static std::atomic<int> pairing{0}; // 再点一次“关联”或解除关联，之前那次就作废
static std::mutex bind_mu;          // 最终绑定和解除互斥，避免解除后又被旧配对绑回去

static void pair() {
  int me = ++pairing;
  auto r = net::sync(30, net::me().m(3, net::device()));
  if (!r || PbIn(*r).n(1)) return tell("msg 取不到匹配码，请稍后再试");
  PbIn m(*r);
  Str code(m.s(2));
  auto ttl = std::chrono::seconds(std::clamp<uint64_t>(m.n(4), 60, 600));
  tell("code " + code + " " + std::to_string(ttl.count() / 60));
  auto drop_code = [&] { net::sync(33, net::me().s(3, code)); };
  for (auto end = Clock::now() + ttl; Clock::now() < end;) {
    std::this_thread::sleep_for(2s);
    if (me != pairing) return drop_code();
    auto s = net::sync(40, net::me().s(3, code));
    if (me != pairing) return drop_code();
    if (!s) continue;
    PbIn x(*s);
    if (x.n(1) == 2) return tell("msg 匹配码已失效");
    if (x.n(1) != 1 || x.s(2).empty()) continue;
    if (x.n(3)) { // 对端需要再次确认：不自动绑定
      drop_code();
      return tell("msg 手机端需要确认后才能关联，请重试");
    }
    {
      std::lock_guard<std::mutex> lk(bind_mu);
      if (me != pairing) return drop_code();
      auto b = net::sync(32, net::me().s(3, x.s(2)));
      if (me != pairing) return;
      if (!b || PbIn(*b).n(1)) return tell("msg 关联失败 " + Str(b ? PbIn(*b).s(4) : ""));
    }
    jobs.post(check_group);
    return tell("msg 关联成功");
  }
  drop_code();
  if (me == pairing) tell("msg 匹配码已过期");
}

// 只让本机退出同步组，不动组里的其他设备
static void unpair() {
  ++pairing; // 作废正在进行的配对
  std::lock_guard<std::mutex> lk(bind_mu);
  auto r = net::sync(35, net::me().n(3, net::uin));
  jobs.post(check_group);
  tell(r && !PbIn(*r).n(1) ? "msg 已解除关联" : "msg 解除关联没有成功，请稍后再试");
}

static void commands() {
  Str l;
  for (char c; ipc::full(3, &c, 1, false);) {
    if (c != '\n') {
      l += c;
      continue;
    }
    if (!net::online)
      tell("msg 还没连上网，请稍后再试");
    else if (l == "pair")
      std::thread(pair).detach();
    else if (l == "unpair")
      std::thread(unpair).detach();
    l.clear();
  }
  _exit(0); // 插件没了，跟着退出
}

// 插件在 fd 3 发来的第一行：config <名字 hex> <代理 hex> <同步><剪贴板><图片><词库><官方词库>
static bool read_config() {
  Str l;
  for (char c; ipc::full(3, &c, 1, false);) {
    if (c == '\n') break;
    l += c;
  }
  if (l.rfind("config ", 0)) return false;
  size_t a = 7, b = l.find(' ', a), c = b == Str::npos ? b : l.find(' ', b + 1);
  if (c == Str::npos) return false;
  cfg.name = ipc::unhex(l.substr(a, b - a));
  cfg.proxy = ipc::unhex(l.substr(b + 1, c - b - 1));
  Str f = l.substr(c + 1);
  size_t i = 0;
  for (bool *b : {&cfg.sync, &cfg.clipboard, &cfg.images, &cfg.dict, &cfg.words}) *b = i < f.size() && f[i++] == '1';
  if (cfg.name.empty()) cfg.name = "Linux";
  return true;
}

int main() {
  signal(SIGPIPE, SIG_IGN);
  umask(0077);
  if (!read_config()) _exit(0); // 插件没发配置或已经退出
  fs::create_directories(data_path(""));
  std::thread(commands).detach();
  wslink::install(cfg.proxy);
  Str dir = fs::read_symlink("/proc/self/exe").parent_path();
  if (!cfg.sync) words::only(dir);
  if (int s = ipc::open("wetype-net.sock", true); s < 0)
    log("开不了本机套接字：%s", strerror(errno));
  else
    std::thread([s] {
      for (;;)
        if (int c = ipc::accept(s); c >= 0)
          std::thread(serve_engine, c).detach();
        else
          std::this_thread::sleep_for(1s);
    }).detach();
  if (!net::start(dir)) {
    log("登录失败");
    std::this_thread::sleep_for(25s);
    _exit(1);
  } // 插件会再拉起
  if (cfg.clipboard && !clip::start([] { jobs.post(sync_clip::changed); })) log("连不上 X11，剪贴板不同步");
  sync_clip::last = sync_clip::print(clip::read(cfg.images)); // 启动前就在剪贴板里的不发
  log("已登录");
  tell("online 1");
  refresh_group();
  if (auto g = group(); g.id && g.my_name != cfg.name) net::sync(79, Pb().s(2, cfg.name));
  catch_up();
  sync_dict();
  net::ready = true;
  for (int failed = 0;;) {
    jobs.run_until(Clock::now() + (failed ? 10s : 25s));
    if (net::sync(1, Pb())) {
      failed = 0;
      if (!net::online)
        resume();
      else
        check_group();
      if (Clock::now() - dict_at > 30min) sync_dict();
      words::check();
    } // 对端增删设备不一定有推送，顺便查一次
    else {
      if (net::online) tell("online 0");
      net::online = false;
      if (++failed >= 40) {
        log("长时间连不上，重新启动");
        _exit(1);
      }
    }
  }
}
