// 引擎 <-> wxnet：把引擎的业务请求经 $XDG_RUNTIME_DIR/wetype-net.sock
// 转出去（只有词库同步类请求会放行）。
#pragma once
#include "ipc.h"
#include "wxime.h"
#include <atomic>
#include <cstddef>
#include <chrono>
#include <map>
#include <mutex>
#include <string>
#include <thread>

// 注意：这几个接口在 Windows 上是传指针（大结构体的调用约定），在 SysV 上是按值放在栈上。
struct LoginParam {
  char head[0x20];
  const char *channel;
  int channel_len;
  const char *device_code;
  int device_code_len;
  char debug_net;
  char tail[0x43];
};

static_assert(sizeof(LoginParam) == 0x80 && offsetof(LoginParam, device_code_len) == 0x38 &&
              offsetof(LoginParam, debug_net) == 0x3c);

struct CosApi {
  int32_t (*download)(WximeCosParam);
  int32_t (*upload)(WximeCosParam);
  void *r[2];
};

extern "C" int wxime_reset_user_id(const char *, int);
extern "C" {
typedef void (*net_done)(void *, int, int, const void *, int);
void wxnative_set_net(int (*)(int, int, const void *, int, unsigned, void *, net_done),
                      void (*)(void *, void (*)(void *, int)));
int wxime_network_login(LoginParam);
void wxime_register_client_cos_api(CosApi);
void wxime_client_cos_job_completed(int32_t, int32_t);
void wxime_group_sync_info_changed(WximeGroupSyncInfo);
}

namespace net {
struct Job {
  void *user;
  net_done cb;
  bool cos;
};

inline std::mutex mu;
inline std::map<int, Job> jobs;
inline int fd = -1, next_task = 1;

inline void finish(int task, const Job &j, int err, const std::string &body) {
  if (j.cos)
    wxime_client_cos_job_completed(task, err ? -1 : 0);
  else if (j.cb)
    j.cb(j.user, task, err, body.data(), body.size());
}

inline void reader(int f) {
  for (;;) {
    uint32_t h[3];
    std::string b;
    if (!ipc::full(f, h, 12, false) || h[0] < 8 || h[0] > (16u << 20)) break;
    b.resize(h[0] - 8);
    if (!ipc::full(f, b.data(), b.size(), false)) break;
    Job j;
    {
      std::lock_guard g(mu);
      auto it = jobs.find(h[1]);
      if (it == jobs.end()) continue;
      j = it->second;
      jobs.erase(it);
    }
    finish(h[1], j, (int)h[2], b);
  }
  std::map<int, Job> left;
  {
    std::lock_guard g(mu);
    if (fd == f) fd = -1;
    ::close(f);
    left.swap(jobs);
  }
  for (auto &[t, j] : left) finish(t, j, -1, {});
}

inline int submit(int cmd, int sub, const std::string &body, unsigned timeout, Job j) {
  std::lock_guard g(mu);
  if (fd < 0) {
    fd = ipc::open("wetype-net.sock", false);
    if (fd < 0) return -1;
    std::thread(reader, fd).detach();
  }
  int task = next_task++;
  if (next_task <= 0) next_task = 1;
  uint32_t h[5] = {16 + (uint32_t)body.size(), (uint32_t)task, (uint32_t)cmd, (uint32_t)sub,
                   timeout && timeout <= 120000 ? timeout : 5000};
  jobs[task] = j;
  if (!ipc::full(fd, h, 20, true) || !ipc::put(fd, body)) {
    jobs.erase(task);
    ::shutdown(fd, SHUT_RDWR);
    return -1;
  }
  return task;
}

// 上屏内容、日志类上报不出本进程（wxnet 那边还会再按白名单拦一次）
inline int send(int cmd, int sub, const void *body, int len, unsigned timeout, void *user, net_done cb) {
  if ((cmd == 4814 && (sub == 17 || sub == 91)) || cmd == 4959) return -1;
  return submit(cmd, sub, std::string(body ? (const char *)body : "", body ? len : 0), timeout,
                {user, cb, false});
}

inline void init(void *user, void (*cb)(void *, int)) {
  std::thread([=] {
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    cb(user, 0);
  }).detach();
}

inline int cos(int cmd, const WximeCosParam *p) {
  if (!p || !p->url.ptr || !p->file_path.ptr) return -1;
  return submit(cmd, 0,
                std::string(p->url.ptr, p->url.len) + '\0' + std::string(p->file_path.ptr, p->file_path.len),
                120000, {nullptr, nullptr, true});
}

inline int32_t up(WximeCosParam p) { return cos(-100, &p); }

inline int32_t down(WximeCosParam p) { return cos(-101, &p); }

inline void setup() {
  wxnative_set_net(send, init);
  wxime_register_client_cos_api({down, up, {}});
}
} // namespace net
