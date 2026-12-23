#include "clip.h"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <future>
#include <map>
#include <mutex>
#include <poll.h>
#include <sys/eventfd.h>
#include <thread>
#include <unistd.h>
#include <xcb/xcb.h>
#include <xcb/xfixes.h>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#include <stb/stb_image.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb/stb_image_write.h>
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Data = std::shared_ptr<const std::string>;

namespace {
constexpr size_t kChunk = 200 << 10;
const char *const kText[] = {"UTF8_STRING", "text/plain;charset=utf-8", "text/plain"}, *const kImage[] = {
                                                                                           "image/png",
                                                                                           "image/jpeg",
                                                                                           "image/gif",
                                                                                           "image/webp"};

struct Ev {
  void operator()(void *p) const { free(p); }
};
template <class T> using X = std::unique_ptr<T, Ev>;

struct Worker {
  xcb_connection_t *c = nullptr;
  xcb_window_t win = 0;
  int wake = -1, xfixes = 0;
  xcb_atom_t clipboard = 0, prop = 0;
  xcb_timestamp_t now = 0, owned = 0;
  std::map<std::string, xcb_atom_t> atoms;
  std::vector<std::pair<std::string, Data>> offer;
  std::function<void()> changed;

  struct Out {
    xcb_atom_t target;
    Data d;
    size_t pos = 0;
  };

  std::map<std::pair<xcb_window_t, xcb_atom_t>, Out> sending;
  std::mutex mu;
  std::deque<std::function<void()>> jobs;

  xcb_atom_t atom(const std::string &n) {
    auto &a = atoms[n];
    if (!a) {
      X<xcb_intern_atom_reply_t> r(
          xcb_intern_atom_reply(c, xcb_intern_atom(c, 0, n.size(), n.data()), nullptr));
      if (r) a = r->atom;
    }
    return a;
  }

  bool open() {
    int sn = 0;
    c = xcb_connect(nullptr, &sn);
    if (xcb_connection_has_error(c)) return false;
    auto it = xcb_setup_roots_iterator(xcb_get_setup(c));
    while (sn-- > 0) xcb_screen_next(&it);
    auto *q = xcb_get_extension_data(c, &xcb_xfixes_id);
    if (!q || !q->present) return false;
    xfixes = q->first_event;
    win = xcb_generate_id(c);
    uint32_t mask = XCB_EVENT_MASK_PROPERTY_CHANGE;
    xcb_create_window(c, 0, win, it.data->root, -10, -10, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_ONLY,
                      XCB_COPY_FROM_PARENT, XCB_CW_EVENT_MASK, &mask);
    X<xcb_xfixes_query_version_reply_t>(
        xcb_xfixes_query_version_reply(c, xcb_xfixes_query_version(c, 5, 0), nullptr));
    clipboard = atom("CLIPBOARD");
    prop = atom("WX_NATIVE_CLIP");
    xcb_xfixes_select_selection_input(c, win, clipboard, XCB_XFIXES_SELECTION_EVENT_MASK_SET_SELECTION_OWNER);
    xcb_flush(c);
    wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    return true;
  }

  void wait(int ms, bool jobs_too) {
    pollfd p[2] = {{xcb_get_file_descriptor(c), POLLIN, 0}, {jobs_too ? wake : -1, POLLIN, 0}};
    poll(p, 2, ms);
    if (p[1].revents) {
      uint64_t v;
      (void)!::read(wake, &v, 8);
    }
  }

  void run() {
    for (;;) {
      X<xcb_generic_event_t> e(xcb_poll_for_event(c));
      if (e) {
        handle(e.get());
        continue;
      }
      if (xcb_connection_has_error(c)) _exit(5);
      std::function<void()> j;
      {
        std::lock_guard g(mu);
        if (!jobs.empty()) j = std::move(jobs.front()), jobs.pop_front();
      }
      if (j) {
        j();
        continue;
      }
      xcb_flush(c);
      wait(10000, true);
    }
  } // X 断开就退出，由输入法插件重启

  template <class F> auto call(F f) {
    auto p = std::make_shared<std::promise<decltype(f())>>();
    auto r = p->get_future();
    {
      std::lock_guard g(mu);
      jobs.push_back([p, f] { p->set_value(f()); });
    }
    uint64_t v = 1;
    (void)!::write(wake, &v, 8);
    return r.get();
  }

  void handle(xcb_generic_event_t *e) {
    int t = e->response_type & 127;
    if (t == xfixes) {
      auto *n = (xcb_xfixes_selection_notify_event_t *)e;
      now = n->timestamp;
      if (n->owner != win) {
        offer.clear();
        changed();
      }
    } else if (t == XCB_SELECTION_REQUEST)
      serve((xcb_selection_request_event_t *)e);
    else if (t == XCB_PROPERTY_NOTIFY) {
      auto *p = (xcb_property_notify_event_t *)e;
      now = p->time;
      if (p->state == XCB_PROPERTY_DELETE) next({p->window, p->atom});
    }
  }

  void put(xcb_window_t w, xcb_atom_t p, xcb_atom_t type, int fmt, uint32_t n, const void *d) {
    xcb_change_property(c, XCB_PROP_MODE_REPLACE, w, p, type, fmt, n, d);
  }

  void serve(xcb_selection_request_event_t *r) {
    xcb_atom_t p = r->property ? r->property : r->target;
    bool ok = r->selection == clipboard && !offer.empty();
    if (ok) {
      if (r->target == atom("TARGETS")) {
        std::vector<xcb_atom_t> v{atom("TARGETS"), atom("TIMESTAMP")};
        for (auto &o : offer) v.push_back(atom(o.first));
        put(r->requestor, p, XCB_ATOM_ATOM, 32, v.size(), v.data());
      } else if (r->target == atom("TIMESTAMP"))
        put(r->requestor, p, XCB_ATOM_INTEGER, 32, 1, &owned);
      else {
        Data d;
        for (auto &o : offer)
          if (atom(o.first) == r->target) {
            d = o.second;
            break;
          }
        if (!d)
          ok = false;
        else if (d->size() <= kChunk)
          put(r->requestor, p, r->target, 8, d->size(), d->data());
        else {
          uint32_t m = XCB_EVENT_MASK_PROPERTY_CHANGE, n = d->size();
          xcb_change_window_attributes(c, r->requestor, XCB_CW_EVENT_MASK, &m);
          put(r->requestor, p, atom("INCR"), 32, 1, &n);
          sending[{r->requestor, p}] = {r->target, d};
        }
      }
    }
    uint32_t raw[8]{}; // xcb_send_event 固定读 32 字节，事件结构只有 24 字节
    auto &n = *reinterpret_cast<xcb_selection_notify_event_t *>(raw);
    n.response_type = XCB_SELECTION_NOTIFY;
    n.time = r->time;
    n.requestor = r->requestor;
    n.selection = r->selection;
    n.target = r->target;
    n.property = ok ? p : XCB_NONE;
    xcb_send_event(c, 0, r->requestor, 0, (char *)raw);
    xcb_flush(c);
  }

  void next(std::pair<xcb_window_t, xcb_atom_t> k) {
    auto i = sending.find(k);
    if (i == sending.end()) return;
    auto &o = i->second;
    size_t n = std::min(kChunk, o.d->size() - o.pos);
    put(k.first, k.second, o.target, 8, n, o.d->data() + o.pos);
    xcb_flush(c);
    o.pos += n;
    if (!n) sending.erase(i);
  }

  bool own(std::vector<std::pair<std::string, Data>> o) {
    xcb_atom_t t = atom("WX_NATIVE_TIME");
    put(win, t, XCB_ATOM_STRING, 8, 0, "");
    xcb_flush(c);
    bool got = false;
    for (auto end = Clock::now() + 2s; !got && Clock::now() < end;) {
      X<xcb_generic_event_t> e(xcb_poll_for_event(c));
      if (!e) {
        wait(100, false);
        continue;
      }
      auto *p = (xcb_property_notify_event_t *)e.get();
      if ((e->response_type & 127) == XCB_PROPERTY_NOTIFY && p->window == win && p->atom == t)
        now = p->time, got = true;
      else
        handle(e.get());
    }
    if (!got) return false;
    sending.clear();
    offer = std::move(o);
    owned = now;
    xcb_set_selection_owner(c, win, clipboard, now);
    X<xcb_get_selection_owner_reply_t> r(
        xcb_get_selection_owner_reply(c, xcb_get_selection_owner(c, clipboard), nullptr));
    return r && r->owner == win;
  }

  // 取一种格式；对方不给、超时、超过上限都算失败
  bool fetch(const char *target, size_t max, std::string &out) {
    xcb_atom_t t = atom(target), incr = atom("INCR");
    out.clear();
    xcb_delete_property(c, win, prop);
    xcb_convert_selection(c, win, clipboard, t, prop, now);
    xcb_flush(c);
    bool inc = false;
    auto end = Clock::now() + 3s;
    while (Clock::now() < end) {
      X<xcb_generic_event_t> e(xcb_poll_for_event(c));
      if (!e) {
        if (xcb_connection_has_error(c)) return false;
        wait(100, false);
        continue;
      }
      int ty = e->response_type & 127;
      bool ready = false;
      if (auto *n = (xcb_selection_notify_event_t *)e.get();
          ty == XCB_SELECTION_NOTIFY && n->requestor == win && n->target == t) {
        if (!n->property) return false;
        ready = !inc;
      } else if (auto *p = (xcb_property_notify_event_t *)e.get();
                 inc && ty == XCB_PROPERTY_NOTIFY && p->window == win && p->atom == prop)
        ready = p->state == XCB_PROPERTY_NEW_VALUE;
      else
        handle(e.get());
      if (!ready) continue;
      X<xcb_get_property_reply_t> r(xcb_get_property_reply(
          c, xcb_get_property(c, 1, win, prop, XCB_GET_PROPERTY_TYPE_ANY, 0, UINT32_MAX / 4), nullptr));
      if (!r) return false;
      if (r->type == incr) {
        inc = true;
        end = Clock::now() + 10s;
        xcb_flush(c);
        continue;
      }
      size_t n = xcb_get_property_value_length(r.get());
      if (inc && !n) return true;
      out.append((char *)xcb_get_property_value(r.get()), n);
      if (out.size() > max) return false;
      if (!inc) return true;
      end = Clock::now() + 5s;
      xcb_flush(c);
    }
    return false;
  }

  std::vector<xcb_atom_t> targets() {
    std::string d;
    fetch("TARGETS", 1 << 16, d);
    std::vector<xcb_atom_t> v(d.size() / 4);
    memcpy(v.data(), d.data(), v.size() * 4);
    return v;
  }

  // 与官方 Mac 版的规则一致：密码不读；图片文件当图片，其他文件跳过；其余先看图片再看文字
  clip::Content get(bool images) {
    auto t = targets();
    clip::Content r;
    auto has = [&](const char *n) { return std::find(t.begin(), t.end(), atom(n)) != t.end(); };
    auto take = [&](const char *m, auto kind) {
      if (fetch(m, clip::kMax, r.data) && !r.data.empty()) r.kind = kind;
      return r;
    };
    if (has("x-kde-passwordManagerHint")) return r;
    if (has("text/uri-list")) {
      std::string u;
      if (images && fetch("text/uri-list", clip::kMax, u)) load_image_file(u, r);
      return r;
    }
    if (images)
      for (auto *m : kImage)
        if (has(m)) return take(m, clip::Content::Image);
    for (auto *m : kText)
      if (has(m)) return take(m, clip::Content::Text);
    return r;
  }

  static void load_image_file(const std::string &uris, clip::Content &r) {
    if (!uris.starts_with("file://")) return;
    std::string path;
    for (size_t i = 7; i < uris.size() && uris[i] != '\r' && uris[i] != '\n'; i++)
      if (uris[i] == '%' && i + 2 < uris.size())
        path += (char)strtol(uris.substr(i + 1, 2).c_str(), nullptr, 16), i += 2;
      else
        path += uris[i];
    std::error_code e;
    if (!std::filesystem::is_regular_file(path, e) || std::filesystem::file_size(path, e) > clip::kMax)
      return;
    std::ifstream f(path, std::ios::binary);
    std::string d{std::istreambuf_iterator<char>(f), {}};
    if (clip::image_mime(d)) r = {clip::Content::Image, std::move(d)};
  }
};

Worker *w;
} // namespace

bool clip::start(std::function<void()> f) {
  auto *x = new Worker;
  x->changed = std::move(f);
  if (!x->open()) {
    delete x;
    return false;
  }
  w = x;
  std::thread([x] { x->run(); }).detach();
  return true;
}

clip::Content clip::read(bool images) {
  return w ? w->call([=] { return w->get(images); }) : Content{};
}

bool clip::write_text(const std::string &t) {
  if (!w) return false;
  auto d = std::make_shared<const std::string>(t);
  return w->call([=] {
    return w->own(
        {{"UTF8_STRING", d}, {"text/plain;charset=utf-8", d}, {"text/plain", d}, {"STRING", d}, {"TEXT", d}});
  });
}

bool clip::write_image(const std::string &mime, const std::string &data) {
  if (!w) return false;
  std::vector<std::pair<std::string, Data>> o{{mime, std::make_shared<const std::string>(data)}};
  if (mime == "image/jpeg") {
    int x, y, n;
    if (auto *p = stbi_load_from_memory((const unsigned char *)data.data(), data.size(), &x, &y, &n, 3)) {
      std::string png;
      stbi_write_png_compression_level = 3;
      stbi_write_png_to_func([](void *u, void *d, int k) { ((std::string *)u)->append((char *)d, k); }, &png,
                             x, y, 3, p, x * 3);
      stbi_image_free(p);
      if (!png.empty())
        o.insert(o.begin(), {"image/png", std::make_shared<const std::string>(std::move(png))});
    }
  } // 很多程序只认 PNG
  return w->call([=] { return w->own(o); });
}

const char *clip::image_mime(std::string_view d) {
  if (d.starts_with("\x89PNG\r\n\x1a\n")) return kImage[0];
  if (d.starts_with("\xff\xd8\xff")) return kImage[1];
  if (d.starts_with("GIF8")) return kImage[2];
  if (d.size() > 12 && d.starts_with("RIFF") && d.substr(8, 4) == "WEBP") return kImage[3];
  return nullptr;
}
