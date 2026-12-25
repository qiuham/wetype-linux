// Fcitx5 插件：把按键排队交给引擎进程，按回复刷新界面。平时不等引擎，只有顺序会乱时才短暂等一下（drain）。
#include "ipc.h"
#include "proto.h"
#include "text.h"
#include <algorithm>
#include <chrono>
#include <deque>
#include <dlfcn.h>
#include <fcitx-config/configuration.h>
#include <fcitx-config/iniparser.h>
#include <fcitx-utils/event.h>
#include <fcitx-utils/keysym.h>
#include <fcitx-utils/log.h>
#include <fcitx-utils/utf8.h>
#include <fcitx/addonfactory.h>
#include <fcitx/addonmanager.h>
#include <fcitx/candidatelist.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputmethodengine.h>
#include <fcitx/inputpanel.h>
#include <fcitx/instance.h>
#include <fcntl.h>
#include <poll.h>
#include <fcitx/action.h>
#include <fcitx/menu.h>
#include <fcitx/statusarea.h>
#include <fcitx/userinterfacemanager.h>
#include <fcitx-utils/standardpath.h>
#include <fcitx-utils/stringutils.h>
#include <notifications_public.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
using namespace fcitx;
FCITX_CONFIGURATION(NetConfig, Option<bool> enabled{this, "Enabled", "开启", false};
                    Option<bool> clipboard{this, "ClipboardSync", "同步剪贴板", true};
                    Option<bool> image{this, "ImageSync", "同步图片", true};
                    Option<bool> dict{this, "UserDictSync", "同步个人词库和常用语", true};
                    Option<std::string> name{this, "DeviceName", "本机名字", "Linux"};);
// 模糊音：配置名就是传给引擎的名字（不能带 =，会存坏）
FCITX_CONFIGURATION(FuzzyConfig, Option<bool> enabled{this, "Enabled", "开启", false};
                    Option<bool> z{this, "z_zh", "z = zh", true};
                    Option<bool> c{this, "c_ch", "c = ch", true};
                    Option<bool> s{this, "s_sh", "s = sh", true}; Option<bool> n{this, "n_l", "n = l", false};
                    Option<bool> h{this, "h_f", "h = f", false}; Option<bool> r{this, "r_l", "r = l", false};
                    Option<bool> g{this, "g_k", "g = k", false};
                    Option<bool> an{this, "an_ang", "an = ang", false};
                    Option<bool> en{this, "en_eng", "en = eng", false};
                    Option<bool> in{this, "in_ing", "in = ing", false};
                    Option<bool> ian{this, "ian_iang", "ian = iang", false};
                    Option<bool> uan{this, "uan_uang", "uan = uang", false};
                    Option<bool> hui{this, "hui_fei", "hui = fei", false};
                    Option<bool> huang{this, "huang_wang", "huang = wang", false};);
FCITX_CONFIGURATION(
    WxConfig, Option<int, IntConstrain> pageSize{this, "PageSize", "每页候选数", 7, IntConstrain(3, 9)};
    Option<bool> chinesePunct{this, "ChinesePunctuation", "使用中文标点", true};
    Option<bool> halfAfterAscii{this, "HalfWidthAfterAscii", "字母或数字后用英文标点", true};
    Option<bool> smartPunct{this, "SmartPunctuation", "智能标点（数字之间自动换成英文标点，如 12:00）", true};
    Option<bool> symbolPair{this, "SymbolPair", "括号自动补全", false};
    Option<bool> spaceDigit{this, "SpaceDigit", "中文与数字间自动添加空格", false};
    Option<bool> spaceEnglish{this, "SpaceEnglish", "中文与英文间自动添加空格", false};
    Option<bool> inlinePreedit{this, "InlinePreedit", "在输入框里显示拼音", true};
    Option<bool> smartSpell{this, "SmartSpelling", "智能拼写（拼错一两个字母也能认出词）", true};
    Option<bool> words{this, "WordPacks", "自动更新官方词库（新词、热词）", true};
    Option<bool> offline{this, "Offline", "单机模式（不联网）", false};
    Option<std::string> proxy{this, "Proxy", "代理（留空用系统设置）", ""};
    Option<FuzzyConfig> fuzzy{this, "Fuzzy", "模糊音"};
    Option<NetConfig> network{this, "Network", "多端同步"};);

// 启动同目录下的程序，用一对 socket 对话（对方是 fd 3）；LD_* 只对桌面有意义，不传给它
struct Child {
  pid_t pid = -1;
  int fd = -1;
};

static std::string selfDir() {
  static char tag;
  Dl_info di;
  std::string p = dladdr(&tag, &di) ? di.dli_fname : "";
  return p.substr(0, p.rfind('/'));
}

static Child spawnChild(std::string bin, std::vector<std::string> args) {
  int sv[2];
  if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv)) return {};
  int child = fcntl(sv[1], F_DUPFD_CLOEXEC, 10);
  ::close(sv[1]);
  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_adddup2(&fa, child, 3);
  posix_spawnattr_t at;
  posix_spawnattr_init(&at);
  sigset_t none, def;
  sigemptyset(&none);
  sigemptyset(&def);
  for (int s : {SIGPIPE, SIGINT, SIGTERM, SIGCHLD, SIGHUP}) sigaddset(&def, s);
  posix_spawnattr_setsigmask(&at, &none);
  posix_spawnattr_setsigdefault(&at, &def);
  posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
  std::vector<char *> argv{bin.data()}, env;
  for (auto &a : args) argv.push_back(a.data());
  argv.push_back(nullptr);
  for (char **e = environ; *e; e++)
    if (strncmp(*e, "LD_", 3)) env.push_back(*e);
  env.push_back(nullptr);
  Child c;
  int rc = posix_spawn(&c.pid, bin.c_str(), &fa, &at, argv.data(), env.data());
  posix_spawn_file_actions_destroy(&fa);
  posix_spawnattr_destroy(&at);
  ::close(child);
  if (rc) {
    ::close(sv[0]);
    FCITX_ERROR() << "wetype-linux: 启动不了 " << bin;
    return {};
  }
  c.fd = sv[0];
  return c;
}

// 关掉 fd，对方会自己收尾退出（词库要落盘）；半秒没退或已经卡死（force）才强制结束
static void endChild(Child &c, bool force = false) {
  if (c.fd >= 0) ::close(c.fd);
  for (int i = 0; !force && c.pid > 0 && i < 50; i++) {
    if (::waitpid(c.pid, nullptr, WNOHANG))
      c.pid = -1;
    else
      ::usleep(10000);
  }
  if (c.pid > 0) {
    ::kill(c.pid, SIGKILL);
    ::waitpid(c.pid, nullptr, 0);
  }
  c = {};
}

// ---------- 引擎进程 ----------
class Engine {
public:
  using Dead = std::function<void()>;
  using OnReply = std::function<void(proto::Reply &)>;

  Engine(EventLoop &loop, OnReply r, Dead d) : loop_(loop), reply_(std::move(r)), dead_(std::move(d)) {}

  ~Engine() { stop(); }

  bool send(const proto::Request &q) {
    if (fd_ < 0 && !start()) return false;
    out_.push_back(proto::enc(q));
    if (!inflight_++) arm();
    if (flush()) return true;
    shut();
    return false;
  }

  // 模糊音等启动参数；改了就换一个新的引擎进程
  bool setArgs(std::string a) {
    if (a == args_) return false;
    args_ = std::move(a);
    return true;
  }

  // 等手上的请求都有回复，最多 0.1 秒；后面的事要排在上屏之后时用
  void drain() {
    uint64_t end = now(CLOCK_MONOTONIC) + 100000;
    for (uint64_t t; inflight_ > 0 && fd_ >= 0 && (t = now(CLOCK_MONOTONIC)) < end;) {
      pollfd p{fd_, POLLIN, 0};
      if (::poll(&p, 1, (end - t) / 1000 + 1) > 0) read();
    }
  }

  void stop(bool force = false) {
    io_.reset();
    timer_.reset();
    buf_.clear();
    out_.clear();
    inflight_ = 0;
    Child c{pid_, fd_};
    endChild(c, force);
    pid_ = fd_ = -1;
  }

private:
  // 同时在途的请求有上限，避免塞满 socket 缓冲区；其余排在 out_ 里，收到回复再发
  bool flush() {
    while (!out_.empty() && inflight_ - (int)out_.size() < 32) {
      const std::string &f = out_.front();
      ssize_t k;
      do k = ::send(fd_, f.data(), f.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
      while (k < 0 && errno == EINTR);
      if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return true;
      if (k != (ssize_t)f.size()) return false;
      out_.pop_front();
    }
    return true;
  }

  bool start() {
    const char *x = getenv("XDG_DATA_HOME"), *h = getenv("HOME");
    std::string dir = selfDir(),
                data = (x && *x ? std::string(x) : std::string(h ? h : "/tmp") + "/.local/share") +
                       "/wetype-linux";
    Child c = spawnChild(dir + "/wxengine", {dir + "/dict", data, args_});
    if (c.fd < 0) return false;
    pid_ = c.pid;
    fd_ = c.fd;
    io_ = loop_.addIOEvent(fd_, {IOEventFlag::In, IOEventFlag::Hup, IOEventFlag::Err},
                           [this](EventSourceIO *, int, IOEventFlags) {
                             read();
                             return true;
                           });
    return true;
  }

  void read() {
    char b[65536];
    bool eof = false;
    for (;;) {
      ssize_t k = ::recv(fd_, b, sizeof b, MSG_DONTWAIT);
      if (k > 0) {
        buf_.append(b, k);
        continue;
      }
      if (k < 0 && errno == EINTR) continue;
      if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
      eof = true;
      break;
    }
    while (buf_.size() >= 4) {
      uint32_t n;
      memcpy(&n, buf_.data(), 4);
      if (buf_.size() < 4 + n) break;
      std::string f = buf_.substr(4, n);
      buf_.erase(0, 4 + n);
      proto::Reply r;
      if (!proto::dec(f, r)) {
        died();
        return;
      }
      if (--inflight_ > 0)
        arm();
      else
        timer_.reset();
      if (!eof && !flush()) {
        died();
        return;
      }
      pid_t was = pid_;
      reply_(r);
      if (pid_ != was) return;
    }
    if (eof) died();
  } // 先把已收到的回复用完，再当作退出

  void arm() {
    timer_ = loop_.addTimeEvent(CLOCK_MONOTONIC, now(CLOCK_MONOTONIC) + 3000000, 0,
                                [this](EventSourceTime *, uint64_t) {
                                  FCITX_WARN() << "wetype-linux: 引擎 3 秒没有响应，重启";
                                  died();
                                  return true;
                                });
  }

  // 可能正处在 io_/timer_ 自己的回调里：先停用（不然旧计时器会误杀新引擎），下一轮再释放
  void shut() {
    std::shared_ptr<EventSource> i(std::move(io_)), t(std::move(timer_));
    for (auto &e : {i, t})
      if (e) e->setEnabled(false), old_.push_back(e);
    stop(true);
    defer_ = loop_.addDeferEvent([this](EventSource *) {
      old_.clear();
      return true;
    });
  }

  void died() {
    shut();
    dead_();
  }

  EventLoop &loop_;
  std::string args_;
  OnReply reply_;
  Dead dead_;
  int fd_ = -1, inflight_ = 0;
  pid_t pid_ = -1;
  std::string buf_;
  std::deque<std::string> out_;
  std::unique_ptr<EventSourceIO> io_;
  std::unique_ptr<EventSourceTime> timer_;
  std::vector<std::shared_ptr<EventSource>> old_; // 停用了、等下一轮再释放的
  std::unique_ptr<EventSource> defer_;
};

// ---------- 同步程序 wxnet：退出了隔 5 秒重启；对话内容见 wxnet.cpp 开头 ----------
class NetService {
public:
  using OnLine = std::function<void(const std::string &)>;

  NetService(EventLoop &l, OnLine f) : loop_(l), line_(std::move(f)) {}

  ~NetService() { stop(); }

  void restart(const std::string &cfg) { // 空的就只停不启动
    cfg_ = cfg;
    stop();
    if (!cfg.empty()) start();
  }

  void send(const std::string &l) {
    if (c_.fd >= 0) ::send(c_.fd, (l + "\n").data(), l.size() + 1, MSG_NOSIGNAL | MSG_DONTWAIT);
  }

private:
  void stop() {
    io_.reset();
    timer_.reset();
    buf_.clear();
    endChild(c_);
  }

  // 配置由插件读好后作为第一行发给同步程序，它不碰 Fcitx 的配置
  void start() {
    stop();
    c_ = spawnChild(selfDir() + "/wxnet", {});
    if (c_.fd < 0) return;
    send(cfg_);
    io_ = loop_.addIOEvent(c_.fd, {IOEventFlag::In, IOEventFlag::Hup, IOEventFlag::Err},
                           [this](EventSourceIO *, int, IOEventFlags) {
                             read();
                             return true;
                           });
  }

  void read() {
    char b[4096];
    ssize_t k = ::recv(c_.fd, b, sizeof b, MSG_DONTWAIT);
    if (k < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (k <= 0) {
      io_->setEnabled(false);
      line_("online 0");
      timer_ = loop_.addTimeEvent(CLOCK_MONOTONIC, now(CLOCK_MONOTONIC) + 5000000, 0,
                                  [this](EventSourceTime *, uint64_t) {
                                    auto keep = std::move(timer_);
                                    start();
                                    return true;
                                  });
      return;
    }
    buf_.append(b, k);
    for (size_t i; (i = buf_.find('\n')) != std::string::npos;) {
      std::string l = buf_.substr(0, i);
      buf_.erase(0, i + 1);
      line_(l);
    }
  }

  EventLoop &loop_;
  OnLine line_;
  Child c_;
  std::string cfg_, buf_;
  std::unique_ptr<EventSourceIO> io_;
  std::unique_ptr<EventSourceTime> timer_;
};

class WxEngine;

struct WxWord : CandidateWord {
  WxWord(WxEngine *e, int i, const std::string &t) : CandidateWord(Text(t)), e_(e), i_(i) {}

  void select(InputContext *ic) const override;
  WxEngine *e_;
  int i_;
};

class WxList : public CandidateList, public PageableCandidateList, public CursorMovableCandidateList {
public:
  WxList(WxEngine *e);

  const Text &label(int i) const override { return labels_[i]; }

  const CandidateWord &candidate(int i) const override { return *words_[i]; }

  int size() const override { return words_.size(); }

  int cursorIndex() const override;

  CandidateLayoutHint layoutHint() const override { return CandidateLayoutHint::NotSet; }

  bool hasPrev() const override;
  bool hasNext() const override;
  void prev() override;
  void next() override;

  bool usedNextBefore() const override { return true; }

  void prevCandidate() override;
  void nextCandidate() override;

private:
  WxEngine *e_;
  std::vector<Text> labels_;
  std::vector<std::unique_ptr<WxWord>> words_;
};

class WxEngine final : public InputMethodEngineV2 {
public:
  WxEngine(Instance *i)
      : inst_(i), eng_(
                      i->eventLoop(), [this](proto::Reply &r) { onReply(r); }, [this] { onDead(); }),
        net_(i->eventLoop(), [this](const std::string &l) { onNet(l); }) {
    initMenu();
    reloadConfig();
  }

  const Configuration *getConfig() const override { return &cfg_; }

  void setConfig(const RawConfig &c) override {
    std::string old = netCfg();
    cfg_.load(c, true);
    saveConfig();
    applyEngine();
    if (old != netCfg())
      restartNet();
    else
      showMenu();
  }

  void reloadConfig() override {
    RawConfig raw;
    readAsIni(raw, "conf/wetype-linux.conf");
    cfg_.load(raw);
    if (auto *p = raw.valueByPath("Network/Proxy"); p && !p->empty()) { // 旧版的代理放在“多端同步”里，搬出来
      if (cfg_.proxy.value().empty()) cfg_.proxy.setValue(*p);
      saveConfig();
    }
    applyEngine();
    restartNet();
  }

  void keyEvent(const InputMethodEntry &, KeyEvent &ev) override {
    if (ev.isRelease()) return;
    auto *ic = ev.inputContext();
    Key k = ev.key().normalize();
    auto sym = k.sym();
    if (Key(sym).isModifier() || ic->capabilityFlags().testAny(CapabilityFlag::PasswordOrSensitive)) return;
    bool plain = !(k.states() & KeyStates{KeyState::Ctrl, KeyState::Alt, KeyState::Super});
    uint32_t u = Key::keySymToUnicode(sym);
    // 不排队的键（快捷键、方向键、翻页键等）要等前面的处理完；没在组词时，正要上屏的字也要先出来
    if (plain && active() ? !queues(sym, u) : committing()) eng_.drain();
    bool busy = active();
    if (!plain) {
      if (!busy) forget();
      return;
    }
    bool caps = ev.rawKey().states().test(KeyState::CapsLock);
    if (ic != icRef_.get()) {
      if (auto *old = icRef_.get(); old && active()) clearUi(old);
      drop();
      forget();
      shown_.clear();
      icRef_ = ic->watch();
      busy = false;
    }
    if (broken()) {
      if (busy) giveUp();
      return;
    } // 引擎连续崩溃：暂时按普通键盘处理
    bool letter = (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z');
    if (letter && (busy || !caps)) {
      push({proto::Text, 0, std::string(1, (char)u)});
      return ev.filterAndAccept();
    }
    if (!busy) {
      if (idleKey(ic, u)) ev.filterAndAccept();
      return;
    }
    ev.filterAndAccept();
    int ps = cfg_.pageSize.value();
    bool settled = !pendingKeys();
    switch (sym) {
    case FcitxKey_BackSpace: return push({proto::Back, sym});
    case FcitxKey_Return:
    case FcitxKey_KP_Enter: return push({proto::Enter, sym});
    case FcitxKey_Escape: return push({proto::Reset});
    case FcitxKey_space: return settled && cur_ ? pick(cur_) : push({proto::Space, sym});
    case FcitxKey_Up:
    case FcitxKey_Page_Up:
    case FcitxKey_minus: return page(-1);
    case FcitxKey_Down:
    case FcitxKey_Page_Down:
    case FcitxKey_equal: return page(1);
    case FcitxKey_Left:
    case FcitxKey_ISO_Left_Tab: return move(-1);
    case FcitxKey_Right: return move(1);
    case FcitxKey_Tab: return move(k.states().test(KeyState::Shift) ? -1 : 1);
    case FcitxKey_apostrophe: return push({proto::Text, 0, "'"});
    default: break;
    }
    if (u >= '1' && u <= '9') {
      int i = u - '1';
      if (settled) {
        i += cur_ / ps * ps;
        if (u - '0' > (uint32_t)ps || i >= (int)st_.cands.size()) return;
        return pick(i);
      }
      return push({proto::Select, (uint32_t)i, std::string(1, (char)u)});
    }
    if (u > 32 && u < 127) {
      std::string p = cfg_.chinesePunct.value() ? punct(u) : "";
      push({proto::Punct, u, p.empty() ? std::string(1, (char)u) : p});
    }
  }

  void activate(const InputMethodEntry &, InputContextEvent &ev) override {
    forget();
    dq_ = sq_ = false;
    ev.inputContext()->statusArea().addAction(StatusGroup::InputMethod, &sync_);
  }

  void deactivate(const InputMethodEntry &, InputContextEvent &ev) override {
    auto *ic = ev.inputContext();
    if (ic == icRef_.get() && active())
      settle(ic, ev.type() == EventType::InputContextSwitchInputMethod);
    else
      clearUi(ic);
    forget();
  }

  void reset(const InputMethodEntry &, InputContextEvent &ev) override {
    if (ev.inputContext() == icRef_.get() && active()) drop();
    forget();
    clearUi(ev.inputContext());
  }

  // 供候选列表使用
  void pick(int i) {
    if (!pendingKeys()) push({proto::Select, (uint32_t)i}); // 又打了字、候选还没刷新时，点的是旧候选，不算
  }

  void page(int d) {
    int ps = cfg_.pageSize.value(), p = cur_ / ps + d;
    if (p < 0 || pendingKeys()) return;
    if (p * ps >= (int)st_.cands.size()) return;
    cur_ = p * ps;
    wantMore();
    show();
  }

  void move(int d) {
    int c = cur_ + d;
    if (pendingKeys() || c < 0 || c >= (int)st_.cands.size()) return;
    cur_ = c;
    wantMore();
    show();
  }

  proto::Reply st_;
  int cur_ = 0;
  WxConfig cfg_;

private:
  // 一次按键请求：记着它属于哪个输入框，结果只送回那里。live = 属于当前正在显示的组词
  struct Item {
    proto::Request q;
    TrackableObjectReference<InputContext> ic;
    bool live;
    int tries = 0;
  };

  bool active() const { return !st_.preedit.empty() || pendingKeys(); }

  bool pendingKeys() const {
    for (auto &x : queue_)
      if (x.live && x.q.type != proto::Reset && x.q.type != proto::More) return true;
    return false;
  }

  // 按了空格、回车等，结果还没回来（包括已经离开的那句）
  bool committing() const {
    return std::any_of(queue_.begin(), queue_.end(), [](const Item &x) {
      return x.ic.isValid() && x.q.type != proto::Text && x.q.type != proto::More && x.q.type != proto::Reset;
    });
  }

  // 组词时可以直接排队交给引擎的键；其余的要看引擎处理完的结果才知道该怎么办
  bool queues(KeySym s, uint32_t u) const {
    if (u >= '1' && u <= '9') return u - '0' <= (uint32_t)cfg_.pageSize.value();
    return s == FcitxKey_BackSpace || s == FcitxKey_Return || s == FcitxKey_KP_Enter ||
           (u >= 32 && u < 127 && u != '-' && u != '=' && u != '\'' && u != '"');
  }

  void push(proto::Request q) {
    if (q.type != proto::Text && q.type != proto::More) hold();
    queue_.push_back({q, icRef_, true});
    if (!retry_ && !eng_.send(q)) onDead(); // 正等着重启引擎的，到时一起重发
  }

  // 结束当前组词：没上屏的拼音作废；之前已按空格/标点/选词的照常送回原输入框
  void drop() {
    st_ = {};
    cur_ = 0;
    push({proto::Reset});
    for (auto &x : queue_) x.live = false;
  }

  // 离开输入框、切换输入法时保住已打的内容。只剩字母时自己上屏，不等引擎，不然接着打的字会跑到前面；
  // 还有选词、退格等没处理完才等引擎。cleared = 预编辑不会被应用提交，要整句自己上屏。
  // 预编辑没显示在应用里的，失焦时没上屏的拼音作废
  void settle(InputContext *ic, bool cleared) {
    std::string raw, shown = cleared ? "" : shown_;
    bool keep = cleared || inlined(ic), letters = keep && takeRaw(raw);
    if (!letters && (keep || committing())) {
      if (keep) push({proto::Enter});
      eng_.drain();
    }
    if (active()) drop();
    clearUi(ic);
    if (!letters) return;
    if (shown.empty())
      emit(ic, raw, false);
    else if (raw.starts_with(shown) && raw != shown) // 前面的应用已经提交了
      ic->commitString(raw.substr(shown.size()));
  }

  // 取走还没上屏的字母；前面还有别的键没处理完时返回 false
  bool takeRaw(std::string &raw) {
    for (auto &x : queue_)
      if (x.live ? x.q.type != proto::Text && x.q.type != proto::More
                 : x.q.type != proto::Reset && x.ic.isValid())
        return false;
    raw = st_.text;
    for (auto &x : queue_)
      if (x.live) {
        if (x.q.type == proto::Text) raw += x.q.text;
        x.ic = {}; // 引擎的结果不要了
      }
    base_.clear();
    baseIc_ = {};
    return true;
  }

  void onReply(proto::Reply &r) {
    if (queue_.empty()) return;
    Item it = std::move(queue_.front());
    queue_.pop_front();
    base_ = r.raw;
    baseIc_ = it.ic;
    auto *ic = it.ic.get();
    if (ic)
      for (auto &a : r.actions) {
        if (a.type == proto::Commit) {
          uint32_t k = it.q.type == proto::Punct && a.text == it.q.text ? it.q.key : 0;
          if (it.live && k && k != '"' && k != '\'') { // 打标点时上一句其实已经上屏了：按没在组词重新判断
            if (!idleKey(ic, k)) ic->commitString(std::string(1, (char)k));
          } else if (it.live)
            emit(ic, a.text, it.q.type == proto::Punct);
          else
            ic->commitString(a.text);
        } else if (it.live) {
          tap(ic, (KeySym)a.key);
          forget();
        }
      }
    if (!it.live) return;
    bool grow = r.raw == st_.raw && r.preedit == st_.preedit && r.cands.size() >= st_.cands.size();
    st_ = std::move(r);
    st_.actions.clear();
    if (!grow) cur_ = 0;
    if (!pendingKeys()) show();
  }

  // ---------- 上屏：智能标点、括号补全、自动空格（规则见 text.h） ----------
  static void tap(InputContext *ic, KeySym k) {
    ic->forwardKey(Key(k));
    ic->forwardKey(Key(k), true);
  }

  static bool surrounding(InputContext *ic) {
    return ic->capabilityFlags().test(CapabilityFlag::SurroundingText) && ic->surroundingText().isValid();
  }

  // 光标前两个字和后一个字；自己刚上屏的最准，其次问应用，都没有就是 0
  struct Around {
    uint32_t prev = 0, last = 0, next = 0;
    bool known = false; // 应用告诉了我们光标周围的实际文字
    bool sel = false;   // 有选区
  };

  Around around(InputContext *ic) {
    Around a;
    bool got = false;
    if (surrounding(ic)) {
      auto &st = ic->surroundingText();
      auto t = text::decode(st.text());
      size_t c = st.cursor();
      if (c <= t.size())
        a = {c > 1 ? t[c - 2] : 0, c ? t[c - 1] : 0, c < t.size() ? t[c] : 0, true, st.anchor() != c},
        got = true;
    }
    if (!got) a.prev = prev_, a.last = last_; // 应用不报告周围文字时，才用自己记的
    return a;
  }

  void remember(const std::string &s) {
    for (uint32_t c : text::decode(s)) prev_ = last_, last_ = c;
  }

  void forget() { prev_ = last_ = 0, rights_.clear(); }

  // symbol：s 以用户刚打的标点结尾，要考虑括号
  void emit(InputContext *ic, std::string s, bool symbol) {
    if (s.empty()) return;
    auto a = around(ic);
    uint32_t end = text::decode(s).back();
    if (symbol && cfg_.symbolPair.value()) {
      std::string sign;
      text::append(sign, end);
      if (!rights_.empty() && rights_.back() == end && (a.known ? a.next == end : last_ != 0)) {
        // 右括号已经补过，移过去就行
        if (s.size() < sign.size()) return;
        s.resize(s.size() - sign.size());
        emit(ic, s, false);
        tap(ic, FcitxKey_Right);
        rights_.pop_back();
        return remember(sign);
      }
      uint32_t right = text::closing(end);
      // 后面紧跟着文字时不补，跟官方一样
      if (right &&
          (!a.next || a.next == ' ' || a.next == '\n' || (!rights_.empty() && a.next == rights_.back()))) {
        s = spaces(a.last, s);
        remember(s);
        size_t cursor = text::decode(s).size();
        text::append(s, right);
        if (ic->capabilityFlags().test(CapabilityFlag::CommitStringWithCursor))
          ic->commitStringWithCursor(s, cursor);
        else
          ic->commitString(s), tap(ic, FcitxKey_Left);
        return rights_.push_back(right);
      }
    }
    s = spaces(a.last, s);
    remember(s);
    ic->commitString(s);
  }

  std::string spaces(uint32_t before, const std::string &s) {
    return text::space(before, s, cfg_.spaceEnglish.value(), cfg_.spaceDigit.value());
  }

  // 没在组词时的普通按键；返回 true 表示已经处理
  bool idleKey(InputContext *ic, uint32_t u) {
    if (u <= 32 || u >= 127) {
      u == ' ' ? remember(" ") : forget();
      return false;
    }
    auto a = around(ic);
    bool smart = cfg_.smartPunct.value() && surrounding(ic) && !a.sel; // 要能改已经上屏的字才行
    std::string one(1, (char)u);
    if (text::digit(u)) {
      if (smart && text::digit(a.prev) && (a.last == U'：' || a.last == U'，')) { // 12：0 → 12:0
        ic->deleteSurroundingText(-1, 1);
        one.insert(0, a.last == U'：' ? ":" : ",");
        remember(one);
        ic->commitString(one);
        return true;
      }
    } else if (!text::letter(u)) {
      bool afterAscii = a.last < 128 && isalnum(a.last) && cfg_.halfAfterAscii.value();
      if (smart && text::digit(a.last) && (u == ':' || u == ','))
        afterAscii = false; // 先按中文，后面跟数字再换
      std::string full = cfg_.chinesePunct.value() ? punct(u) : "";
      std::string p = afterAscii ? "" : full;
      uint32_t logical = u;
      if (full.size() > 1) { // 括号等单个全角字符
        auto d = text::decode(full);
        if (d.size() == 1) logical = d[0];
      }
      bool pairOpen = text::closing(u) || (logical != u && text::closing(logical));
      bool pairClose =
          !rights_.empty() && (rights_.back() == u || (logical != u && rights_.back() == logical));
      if (cfg_.symbolPair.value() && pairClose && p.empty() && logical != u && rights_.back() == logical)
        p = full; // 补过的全角右括号优先于半角规则
      if (!p.empty() || (cfg_.symbolPair.value() && (pairOpen || pairClose))) {
        emit(ic, p.empty() ? one : p, true);
        return true;
      }
    }
    if (spaces(a.last, one) != one) {
      emit(ic, one, false);
      return true;
    }
    remember(one);
    return false;
  }

  bool netOn() const { return !cfg_.offline.value() && cfg_.network.value().enabled.value(); }

  // 发给 wxnet 的配置行，不用联网时为空；名字、代理里可能有任意字符，用十六进制传
  std::string netCfg() const {
    auto n = cfg_.network.value();
    std::string name = n.name.value();
    if (name.empty()) name = "Linux";
    if (cfg_.offline.value() || (!netOn() && !cfg_.words.value())) return "";
    std::string l = "config " + ipc::hex(name) + " " + ipc::hex(cfg_.proxy.value()) + " ";
    for (bool b : {netOn(), n.clipboard.value(), n.image.value(), n.dict.value(), cfg_.words.value()}) l += b ? '1' : '0';
    return l;
  }

  void saveConfig() { // 配置里可能有代理账号密码，只给自己读写
    safeSaveAsIni(cfg_, "conf/wetype-linux.conf");
    ::chmod((StandardPath::global().userDirectory(StandardPath::Type::PkgConfig) + "/conf/wetype-linux.conf")
                .c_str(),
            0600);
  }

  // 模糊音等由引擎自己处理，作为启动参数传过去；变了就换新引擎
  void applyEngine() {
    RawConfig raw;
    cfg_.fuzzy.value().save(raw);
    std::string args;
    if (cfg_.fuzzy.value().enabled.value())
      for (auto &k : raw.subItems())
        if (auto *v = raw.valueByPath(k); v && *v == "True" && k != "Enabled") args += k + " ";
    if (!cfg_.smartSpell.value()) args += "nospell ";
    if (netOn()) args += "net ";
    if (eng_.setArgs(args)) {
      if (auto *ic = icRef_.get(); ic && active()) settle(ic, true);
      retry_.reset();
      queue_.clear();
      base_.clear();
      st_ = {};
      cur_ = 0;
      eng_.stop();
    }
    push({proto::Reset}); // 顺便把引擎先启动好
  }

  // 引擎没了：重启，把最前面那句已打的字母和所有没处理的按键按原样重放
  void onDead() {
    hold(); // 重放期间由我们负责上屏
    uint64_t t = now(CLOCK_MONOTONIC);
    deaths_.push_back(t);
    while (deaths_.front() + 30000000 < t) deaths_.pop_front();
    if (broken()) {
      FCITX_ERROR() << "wetype-linux: 引擎 30 秒内多次退出，暂停使用";
      return giveUp();
    }
    FCITX_WARN() << "wetype-linux: 引擎退出，重启并恢复输入";
    bool live = !st_.preedit.empty();
    st_ = {};
    cur_ = 0;
    if (!queue_.empty()) {
      live = queue_.front().live;
      if (++queue_.front().tries >= 2) skipBad();
    } // 同一个请求两次弄崩引擎：不再重放它
    if (!base_.empty()) queue_.push_front({{proto::Text, 0, base_}, baseIc_, live});
    base_.clear();
    std::erase_if(queue_, [](const Item &x) { return x.q.type == proto::More; });
    resend();
  }

  void resend() {
    retry_.reset();
    for (auto &x : queue_)
      if (!eng_.send(x.q)) {
        retry_ = inst_->eventLoop().addTimeEvent(CLOCK_MONOTONIC, now(CLOCK_MONOTONIC) + 300000, 0,
                                                 [this](EventSourceTime *, uint64_t) {
                                                   auto keep = std::move(retry_);
                                                   onDead();
                                                   return true;
                                                 });
        return;
      }
    if (queue_.empty()) show();
  }

  // 把最前面那句的字母原样上屏并从队列里去掉
  void skipBad() {
    std::string raw = base_;
    base_.clear();
    auto ref = queue_.empty() ? baseIc_ : queue_.front().ic;
    while (!queue_.empty()) {
      auto t = queue_.front().q.type;
      if (t == proto::Text)
        raw += queue_.front().q.text;
      else if (t == proto::Back) {
        if (!raw.empty()) raw.pop_back();
      } else if (t != proto::More) {
        if (t == proto::Punct) raw += queue_.front().q.text;
        if (t == proto::Reset) raw.clear();
        queue_.pop_front();
        break;
      }
      queue_.pop_front();
    }
    if (auto *ic = ref.get(); ic && !raw.empty()) ic->commitString(raw);
  }

  bool broken() { return deaths_.size() >= 6 && deaths_.back() + 30000000 > now(CLOCK_MONOTONIC); }

  void giveUp() {
    while (!queue_.empty()) skipBad();
    if (!base_.empty()) skipBad();
    st_ = {};
    cur_ = 0;
    if (auto *ic = icRef_.get()) clearUi(ic);
  }

  void wantMore() {
    if (st_.more && cur_ + 2 * cfg_.pageSize.value() >= (int)st_.cands.size()) push({proto::More});
  }

  // 应用失焦或重置时会自己提交预编辑。已经按了回车、空格等，内容由引擎上屏，
  // 就让应用别再提交，否则会出现两遍
  void hold() {
    auto *ic = icRef_.get();
    if (shown_.empty() || !ic) return;
    shown_.clear();
    auto &p = ic->inputPanel();
    Text t;
    for (size_t i = 0; i < p.clientPreedit().size(); i++)
      t.append(p.clientPreedit().stringAt(i), p.clientPreedit().formatAt(i) | TextFormatFlag::DontCommit);
    t.setCursor(p.clientPreedit().cursor());
    p.setClientPreedit(t);
    ic->updatePreedit();
  }

  void clearUi(InputContext *ic) {
    if (ic == icRef_.get()) shown_.clear();
    ic->inputPanel().reset();
    ic->updatePreedit();
    ic->updateUserInterface(UserInterfaceComponent::InputPanel);
  }

  bool inlined(InputContext *ic) const {
    return cfg_.inlinePreedit.value() && ic->capabilityFlags().test(CapabilityFlag::Preedit);
  }

  void show() {
    auto *ic = icRef_.get();
    if (!ic) return;
    auto &p = ic->inputPanel();
    p.reset();
    shown_.clear();
    if (!st_.preedit.empty()) {
      bool in = inlined(ic);
      TextFormatFlags f = in ? TextFormatFlags{TextFormatFlag::Underline} : TextFormatFlags{};
      Text t;
      std::string part;
      size_t i = 0;
      for (char c : st_.preedit) { // 引擎加的分词号只显示，不提交
        if (c != '\'' || (i < st_.text.size() && st_.text[i] == c)) {
          part += c, i++;
          continue;
        }
        t.append(part, f);
        t.append("'", f | TextFormatFlag::DontCommit);
        part.clear();
      }
      t.append(part, f);
      t.setCursor(st_.preedit.size());
      if (in) shown_ = t.toStringForCommit();
      if (in)
        p.setClientPreedit(t);
      else
        p.setPreedit(t);
      if (!st_.cands.empty()) p.setCandidateList(std::make_unique<WxList>(this));
    }
    ic->updatePreedit();
    ic->updateUserInterface(UserInterfaceComponent::InputPanel);
  }

  std::string punct(uint32_t c) {
    switch (c) {
    case ',': return "，";
    case '.': return "。";
    case '?': return "？";
    case '!': return "！";
    case ':': return "：";
    case ';': return "；";
    case '\\': return "、";
    case '(': return "（";
    case ')': return "）";
    case '<': return "《";
    case '>': return "》";
    case '[': return "【";
    case ']': return "】";
    case '^': return "……";
    case '_': return "——";
    case '$': return "￥";
    case '~': return "～";
    case '"': return (dq_ = !dq_) ? "“" : "”";
    case '\'': return (sq_ = !sq_) ? "‘" : "’";
    default: return "";
    }
  }

  // ---------- 托盘菜单“多端同步” ----------
  FCITX_ADDON_DEPENDENCY_LOADER(notifications, inst_->addonManager());

  void initMenu() {
    auto &ui = inst_->userInterfaceManager();
    sync_.setShortText("多端同步");
    sync_.setIcon("smartphone");
    sync_.setMenu(&menu_);
    sync_.registerAction("wetype-linux-sync", &ui);
    state_.registerAction("wetype-linux-sync-state", &ui);
    pair_.registerAction("wetype-linux-sync-pair", &ui);
    unpair_.registerAction("wetype-linux-sync-unpair", &ui);
    unpair_.setShortText("解除关联");
    menu_.addAction(&state_);
    menu_.addAction(&pair_);
    pair_.connect<SimpleAction::Activated>([this](InputContext *) {
      if (cfg_.offline.value()) return; // 单机模式不配对
      if (online_) return net_.send("pair");
      wantPair_ = true;
      if (!cfg_.network.value().enabled.value()) {
        cfg_.network.mutableValue()->enabled.setValue(true);
        saveConfig();
        applyEngine();
        restartNet();
      }
    }); // 没开就顺手打开，连上后再出码
    unpair_.connect<SimpleAction::Activated>([this](InputContext *) { net_.send("unpair"); });
  }

  void restartNet() {
    online_ = false;
    if (!netOn()) wantPair_ = false;
    setPeers("");
    code_.clear();
    net_.restart(netCfg());
    showMenu();
  }

  void setPeers(const std::string &names) {
    state_.setMenu(nullptr);
    devices_.clear();
    for (auto &n : stringutils::split(names, "\t")) {
      auto &a = devices_.emplace_back(std::make_unique<SimpleAction>());
      a->setShortText(n);
      a->registerAction("wetype-linux-peer-" + std::to_string(devices_.size()),
                        &inst_->userInterfaceManager());
      peersMenu_.addAction(a.get());
    }
    if (!devices_.empty()) state_.setMenu(&peersMenu_);
  }

  void showMenu() {
    bool off = cfg_.offline.value(), on = cfg_.network.value().enabled.value();
    state_.setShortText(off                ? "单机模式（不联网）"
                        : !on              ? "未开启"
                        : !online_         ? "正在连接……"
                        : devices_.empty() ? "还没有关联设备"
                                           : "已关联 " + std::to_string(devices_.size()) + " 台设备");
    pair_.setShortText(code_.empty() ? "关联其他设备" : "匹配码 " + code_ + "（在手机上输入）");
    menu_.removeAction(&pair_);
    menu_.removeAction(&unpair_);
    if (!off) {
      menu_.addAction(&pair_);
      if (!devices_.empty()) menu_.addAction(&unpair_);
    }
    if (auto *ic = inst_->mostRecentInputContext())
      for (Action *a : {&state_, &pair_, &unpair_, &sync_}) a->update(ic);
  }

  void notify(const std::string &title, const std::string &body, int ms) {
    if (auto *n = notifications())
      note_ = n->call<INotifications::sendNotification>("wetype-linux", note_, "smartphone", title, body,
                                                        std::vector<std::string>{}, ms, nullptr, nullptr);
  }

  void onNet(const std::string &l) {
    size_t i = l.find(' ');
    std::string k = l.substr(0, i), v = i == std::string::npos ? "" : l.substr(i + 1);
    if (k == "online") {
      online_ = v == "1";
      if (online_ && wantPair_) wantPair_ = false, net_.send("pair");
      if (!online_) code_.clear();
    } else if (k == "peers") {
      setPeers(v);
    } else if (k == "code") {
      size_t s = v.find(' ');
      code_ = v.substr(0, s);
      notify("匹配码 " + code_, "在手机的微信输入法里输入它，" + v.substr(s + 1) + " 分钟内有效", 60000);
    } else if (k == "msg") {
      code_.clear();
      notify("多端同步", v, 5000);
    }
    showMenu();
  }

  Menu menu_, peersMenu_;
  std::vector<std::unique_ptr<SimpleAction>> devices_;
  SimpleAction sync_, state_, pair_, unpair_;
  bool online_ = false, wantPair_ = false;
  std::string code_;
  uint32_t note_ = 0;
  Instance *inst_;
  std::deque<Item> queue_;
  std::string base_, shown_; // shown_：应用失焦时会自己提交的那部分
  std::deque<uint64_t> deaths_;
  bool dq_ = false, sq_ = false;
  uint32_t prev_ = 0, last_ = 0; // 刚上屏的最后两个字
  std::vector<uint32_t> rights_; // 自动补上、还没越过的右括号
  TrackableObjectReference<InputContext> icRef_, baseIc_;
  std::unique_ptr<EventSourceTime> retry_;
  Engine eng_;
  NetService net_;
};

void WxWord::select(InputContext *) const { e_->pick(i_); }

WxList::WxList(WxEngine *e) : e_(e) {
  setPageable(this);
  setCursorMovable(this);
  int ps = e->cfg_.pageSize.value(), b = e->cur_ / ps * ps;
  for (int i = b; i < b + ps && i < (int)e->st_.cands.size(); i++)
    labels_.emplace_back(std::to_string(i - b + 1) + " "),
        words_.push_back(std::make_unique<WxWord>(e, i, e->st_.cands[i]));
}

int WxList::cursorIndex() const { return e_->cur_ % e_->cfg_.pageSize.value(); }

bool WxList::hasPrev() const { return e_->cur_ >= e_->cfg_.pageSize.value(); }

bool WxList::hasNext() const {
  int ps = e_->cfg_.pageSize.value();
  return (e_->cur_ / ps + 1) * ps < (int)e_->st_.cands.size();
}

void WxList::prev() { e_->page(-1); }

void WxList::next() { e_->page(1); }

void WxList::prevCandidate() { e_->move(-1); }

void WxList::nextCandidate() { e_->move(1); }

class Factory : public AddonFactory {
  AddonInstance *create(AddonManager *m) override { return new WxEngine(m->instance()); }
};
FCITX_ADDON_FACTORY(Factory)
