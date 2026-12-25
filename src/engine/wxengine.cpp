// 引擎进程：从 fd 3 读请求，驱动 libwxime.so，把结果写回。插件退出（EOF）时跟着退出。
#include "wxime.h"
#include "sesscfg_official.h"
#include "netbridge.h"
#include "proto.h"
#include <condition_variable>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <poll.h>
#include <regex>
#include <unistd.h>
extern "C" {
int wxime_initialize(WximeInitInfo *);
int wxime_config_dict(WximeDictConfig *);
uint64_t wxime_add_cell_dict(const char *path, int type, void *fd);
const char *wxime_get_version();
uint64_t wxime_create_session(WximeSessionConfig *);
void wxime_add_session_listener(uint64_t, WximeListener, void *);
uint8_t wxime_process_input(uint64_t, const char *, uint32_t, const void *, uint32_t);
uint8_t wxime_candidate_next(void *, WximeCandidate *);
void wxime_delete_candidate_iterator(void *);
uint8_t wxime_reset_session(uint64_t);
uint8_t wxime_drop_last(uint64_t, uint8_t, const void *, int);
uint8_t wxime_select_candidate(uint64_t, const char *, uint32_t, const void *, uint32_t, const char *, int,
                               const void *, int, void *, int, void *);
void wxime_finalize();
}
using namespace std::chrono_literals;

struct Cand {
  std::string text, id;
};

static std::mutex mu;
static std::condition_variable cv;

static struct {
  uint64_t cand = 0, pend = 0;
  void *iter = nullptr;
  std::string preedit, emitted;
  bool chosen = false;
} st; // 受 mu 保护

static uint64_t sid;
static std::vector<Cand> cands;
static bool more;
static std::string raw; // 只在主线程用
static const uint32_t kBatch = 45;

// ---------- 与 wxnet 共用的文件 ----------
static std::string base(const char *env, const char *def) {
  const char *x = getenv(env), *h = getenv("HOME");
  return x && *x ? x : std::string(h ? h : "") + def;
}

static std::string net_data(const char *n) {
  return base("XDG_DATA_HOME", "/.local/share") + "/wetype-linux/net/" + n;
}

static std::string line_of(const std::string &path, const std::string &prefix) {
  std::ifstream f(path);
  for (std::string l; getline(f, l);)
    if (l.rfind(prefix, 0) == 0) return l.substr(prefix.size());
  return {};
}

static bool has_token(const std::string &names, const char *t) {
  return (" " + names + " ").find(std::string(" ") + t + " ") != std::string::npos;
}

static bool net_allowed; // 启动参数带 net：同步已开且不是单机模式，才登录联网

// 用 wxnet 的匿名设备身份登录；身份还没生成就下次再试
static bool net_poll() {
  static bool ready, logged;
  if (logged) return true;
  if (!net_allowed) return false;
  if (!ready) {
    net::setup();
    ready = true;
  }
  static std::string code;
  code = line_of(net_data("device"), "code=");
  if (code.empty()) return false;
  static std::string uin;
  uin = line_of(net_data("device"), "uin=");
  if (uin.empty() || uin == "0") return false;
  wxime_reset_user_id(uin.data(), uin.size()); /* 不设的话引擎以为自己是 0 号设备，备份会传错名字 */
  LoginParam p{};
  p.channel = "3";
  p.channel_len = 1;
  p.device_code = code.data();
  p.device_code_len = code.size();
  wxime_network_login(p);
  logged = true;
  return false;
} // 登录要一会儿才生效，下次再来才算好

// ---------- 官方词包（新词、热词）：wxnet 下载好放在 packs/，清单格式见 wxnet.cpp ----------
static std::string packs, pack_list; // 目录；启动时读到的清单，之后变了就在空闲时退出，由插件按需重启

static std::string read_packs() {
  std::ifstream f(packs + "list");
  return {std::istreambuf_iterator<char>(f), {}};
}

// 返回是否加载了词包。loading 里记着连续几次没加载完，满三次就当是词包有问题，停用这一批
static bool load_packs() {
  namespace fs = std::filesystem;
  std::error_code ec;
  pack_list = read_packs();
  if (auto n = fs::file_size(packs + "loading", ec); !ec && n >= 3) {
    fs::rename(packs + "list", packs + "bad", ec);
    fs::last_write_time(packs + "bad", fs::file_time_type::clock::now(), ec); // 从现在起停用一周
    fs::remove(packs + "loading", ec);
    pack_list.clear();
    return false;
  }
  std::istringstream in(pack_list);
  std::string ver, md5, name;
  int type;
  if (!getline(in, ver) || ver != wxime_get_version() || !(in >> type)) return false;
  std::ofstream(packs + "loading", std::ios::app) << 1;
  do {
    if (in >> ver >> md5 >> name && fs::is_regular_file(packs + md5, ec))
      wxime_add_cell_dict((packs + md5).c_str(), type, nullptr);
  } while (in >> type);
  return true;
}

static void on_ctl(int lfd) { // wxnet 通知“去同步词库”，带同步组号和常用语版本号
  int c = ipc::accept(lfd);
  if (c < 0) return;
  timeval tv{1, 0};
  setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  uint64_t m[2];
  char ok = 0;
  if (ipc::full(c, m, 16, false) && net_poll()) {
    WximeGroupSyncInfo i{};
    i.group_id = m[0];
    i.hot_word_current_ver = m[1];
    i.func_switch = 2 | 4; /* 常用语、个人词库 */
    try {
      wxime_group_sync_info_changed(i);
      ok = 1;
    } catch (const std::exception &) {
    }
  }
  ipc::full(c, &ok, 1, true);
  close(c);
}

static void on_event(uint64_t, const int32_t *t, void *const *d, int32_t n, void *) {
  std::lock_guard<std::mutex> g(mu);
  for (int i = 0; i < n; i++) {
    if (t[i] == WXIME_EVT_CANDIDATE_LIST_UPDATE && d[i]) {
      if (st.iter) wxime_delete_candidate_iterator(st.iter);
      st.iter = (void *)((WximeCandidateListEvent *)d[i])->new_iterator;
      st.cand++;
    } else if (t[i] == WXIME_EVT_EMIT && d[i]) {
      auto *e = (WximeEmitEvent *)d[i];
      st.emitted.append(e->str, e->len);
    } else if (t[i] == WXIME_EVT_PENDING) {
      st.preedit.clear();
      st.chosen = false;
      for (auto *p = (WximePendingNode *)d[i]; p; p = p->next) {
        if (p->type <= 1 && p->str)
          st.preedit.append(p->str, p->len);
        else if (p->type == 6)
          st.preedit += '\'';
      }
      for (unsigned char c : st.preedit) st.chosen |= c >= 0x80;
      st.pend++;
    }
  }
  cv.notify_all();
}

static int yes() { return 1; }

// 模糊音：名字由前端传来，如 "z_zh n_l"
static void set_fuzzy(WximeSessionConfig &c, const std::string &names) {
  const std::pair<const char *, uint8_t *> all[] = {
      {"z_zh", &c.enable_z_zh},       {"c_ch", &c.enable_c_ch},
      {"s_sh", &c.enable_s_sh},       {"n_l", &c.enable_nl},
      {"h_f", &c.enable_hf},          {"r_l", &c.enable_rl},
      {"g_k", &c.enable_gk},          {"an_ang", &c.enable_ang},
      {"en_eng", &c.enable_eng},      {"in_ing", &c.enable_ing},
      {"ian_iang", &c.enable_iang},   {"uan_uang", &c.enable_uang},
      {"hui_fei", &c.enable_hui_fei}, {"huang_wang", &c.enable_huang_wang}};
  for (auto &[name, flag] : all) *flag = has_token(names, name);
}

static void log_cb(int, const char *, const char *, ...) {}

static void fetch(uint32_t n) {
  std::lock_guard<std::mutex> g(mu);
  more = false;
  if (!st.iter) return;
  for (uint32_t i = 0; i < n; i++) {
    WximeCandidate c;
    memset(&c, 0, sizeof c);
    if (!wxime_candidate_next(st.iter, &c)) return;
    cands.push_back({std::string(c.text, c.text_len), std::string((const char *)c.id, c.id_len)});
  }
  more = true;
}

// 执行一次引擎调用并等它处理完：预编辑和候选都更新过才算完
template <class F> static std::string run(F f) {
  std::unique_lock<std::mutex> l(mu);
  uint64_t c = st.cand, p = st.pend;
  st.emitted.clear();
  l.unlock();
  try {
    f();
  } catch (const std::exception &) {
    return {};
  } // 引擎拒绝了这次调用，状态没变
  l.lock();
  if (!cv.wait_for(l, 2s, [&] { return st.cand > c && st.pend > p; }))
    _exit(4); /* 没等到通知就继续会让后面的结果错位，交给插件重启 */
  std::string e = std::move(st.emitted);
  st.emitted.clear();
  if (st.preedit.empty()) raw.clear();
  l.unlock();
  cands.clear();
  fetch(kBatch);
  return e;
}

static bool composing() {
  std::lock_guard<std::mutex> g(mu);
  return !st.preedit.empty();
}

static std::string select(size_t i) {
  while (i >= cands.size() && more) fetch(kBatch);
  if (i >= cands.size()) return {};
  Cand c = cands[i];
  return run([&] {
    struct {
      uint64_t z, ms;
    } x{0, (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
               .count()};
    wxime_select_candidate(sid, c.text.data(), c.text.size(), c.id.data(), c.id.size(), nullptr, 0, &x, 16,
                           nullptr, 0, nullptr);
  });
}

static std::string reset() {
  return run([] { wxime_reset_session(sid); });
}

static std::string raw_text() {
  std::lock_guard<std::mutex> g(mu);
  if (!st.chosen) return raw;
  std::string o;
  for (char c : st.preedit)
    if (c != '\'') o += c;
  return o;
}

// 首选一路选到整句上屏
static std::string finish() {
  std::string out;
  for (int k = 0; k < 16 && composing() && !cands.empty(); k++) out += select(0);
  if (composing()) {
    out += raw_text();
    reset();
  }
  return out;
}

static proto::Reply handle(const proto::Request &q) {
  proto::Reply r;
  auto commit = [&](const std::string &s) {
    if (!s.empty()) r.actions.push_back({proto::Commit, 0, s});
  };
  auto fwd = [&] {
    if (q.key) r.actions.push_back({proto::Forward, q.key, {}});
  };
  bool comp = composing();
  switch (q.type) {
  case proto::Text:
    for (char c : q.text) {
      if (raw.size() >= 120) break;
      raw += c;
      commit(run([&] { wxime_process_input(sid, &c, 1, nullptr, 0); }));
    }
    break;
  case proto::Back:
    if (!comp) {
      fwd();
      break;
    }
    if (!raw.empty()) raw.pop_back();
    commit(run([] { wxime_drop_last(sid, 1, nullptr, 0); }));
    {
      std::lock_guard<std::mutex> g(mu);
      auto bare = [](std::string s) {
        std::erase(s, '\'');
        return s;
      };
      if (!st.chosen && bare(raw) != bare(st.preedit)) raw = bare(st.preedit);
    }
    break;
  case proto::Select:
    if (comp)
      commit(select(q.key));
    else
      commit(q.text);
    break;
  case proto::Space:
    if (!comp)
      fwd();
    else if (cands.empty())
      commit(finish());
    else
      commit(select(0));
    break;
  case proto::Enter:
    if (!comp)
      fwd();
    else {
      commit(raw_text());
      reset();
    }
    break;
  case proto::Punct: commit((comp ? finish() : std::string()) + q.text); break;
  case proto::Reset: reset(); break;
  case proto::More:
    if (more) fetch(kBatch);
    break;
  }
  if (composing()) {
    r.text = raw_text();
    std::lock_guard<std::mutex> g(mu);
    r.preedit = st.preedit;
    r.raw = raw;
    r.more = more;
    for (auto &c : cands) r.cands.push_back(c.text);
  }
  return r;
}

static long anon_mb() {
  std::ifstream f("/proc/self/status");
  for (std::string l; getline(f, l);)
    if (l.rfind("RssAnon:", 0) == 0) return atol(l.c_str() + 8) / 1024;
  return 0;
}

int main(int argc, char **argv) {
  if (argc < 3) {
    fprintf(stderr, "用法: wxengine <词库目录> <数据目录> [模糊音]（由输入法插件启动，请求走 fd 3）\n");
    return 2;
  }
  namespace fs = std::filesystem;
  std::string dir = argv[1], work = argv[2], ud = work + "/DictDir2";
  fs::create_directories(ud);
  fs::permissions(work, fs::perms::owner_all);
  if (!getenv("WXENGINE_LOG")) {
    int n = open("/dev/null", O_WRONLY | O_CLOEXEC);
    dup2(n, 1);
    dup2(n, 2);
  } // 引擎日志可能带输入内容，默认丢弃
  WximeInitInfo in;
  memset(&in, 0, sizeof in);
  *(void **)&in = (void *)log_cb;
  in.flag_0x08 = 1;
  in.debug_log_config = "{\"logger\":{\"appender\":{\"type\":\"capi\"}}}";
  in.work_dir = work.data();
  in.uin = "0";
  in.uin_len = 1;
  in.log_level = 4;
  in.platform = 6;
  static std::string ver = line_of(dir + "/../app_version", "");
  for (char &c : ver)
    if (c == '(') c = '.';
  std::erase(ver, ')');
  in.app_ver = ver.data();
  in.app_ver_len = ver.size();
  in.device_name = "linux";
  in.device_name_len = 5;
  in.system_version = "14.0";
  in.system_version_len = 4;
  wxime_initialize(&in);
  std::ifstream f(dir + "/index.json");
  std::string js((std::istreambuf_iterator<char>(f)), {});
  std::regex re("\"name\": *\"([^\"]+)\"[^}]*?\"type\": *([0-9]+)");
  std::vector<std::pair<std::string, int>> fl;
  for (std::sregex_iterator it(js.begin(), js.end(), re), e; it != e; ++it) {
    std::string n = (*it)[1];
    if (n.rfind("cell_dict", 0) && n.rfind("swbd", 0) && fs::exists(dir + "/" + n))
      fl.push_back({dir + "/" + n, stoi((*it)[2])});
  }
  if (fl.empty()) return 2;
  std::vector<WximeDictInfo> di;
  for (auto &x : fl) di.push_back({0, x.first.c_str(), x.second, 0});
  WximeDictConfig dc;
  memset(&dc, 0, sizeof dc);
  dc.dicts = di.data();
  dc.count = di.size();
  dc.user_dict = ud.c_str();
  wxime_config_dict(&dc);
  packs = work + "/packs/";
  bool loaded = load_packs();
  WximeSessionConfig sc;
  memcpy(&sc, wxime_official_sesscfg, sizeof sc);
  sc.cfg_cb_0xe8 = yes;
  sc.app_name = "linux";
  sc.app_name_len = 5;
  std::string args = argc > 3 ? argv[3] : "";
  set_fuzzy(sc, args);
  net_allowed = has_token(args, "net");
  if (has_token(args, "nospell")) // 智能拼写：漏字、相邻键、顺序颠倒、多打一字的纠错
    sc.enable_shift_key_correction = sc.enable_exchange = sc.enable_keyboard_neighbour =
        sc.enable_insert_at_middle = sc.enable_skip = 0;
  sid = wxime_create_session(&sc);
  if (!sid) return 3;
  wxime_add_session_listener(sid, on_event, nullptr);
  if (loaded) { // 试打一次，没出事才算加载成功
    for (char c : std::string("nihao")) handle({proto::Text, 0, std::string(1, c)});
    handle({proto::Reset});
    std::error_code ec;
    fs::remove(packs + "loading", ec);
  }
  net_poll();
  int cfd = ipc::open("wetype-engine.sock", true);
  for (;;) {
    pollfd p[2] = {{3, POLLIN, 0}, {cfd, POLLIN, 0}};
    int k = poll(p, 2, 10000);
    if (k < 0 && errno != EINTR) break;
    if (k <= 0) {
      net_poll();
      if (!composing() && (anon_mb() > 400 || read_packs() != pack_list)) break;
      continue;
    }
    if (p[1].revents) on_ctl(cfd);
    if (!p[0].revents) continue; // 空闲时占用过大或词包有更新就退出，插件会按需重启
    uint32_t n;
    std::string b;
    if (!ipc::full(3, &n, 4, false) || n > 65536) break;
    b.resize(n);
    if (!ipc::full(3, b.data(), n, false)) break;
    proto::Request q;
    if (!proto::dec(b, q)) break;
    if (!ipc::put(3, proto::enc(handle(q)))) break;
  }
  wxime_finalize();
  _exit(0);
}
