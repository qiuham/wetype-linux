// macOS 引擎在 Linux 上缺的那一小层。每个函数只做一件事：补缺失的符号，或翻译数值/布局不同的参数。
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <dlfcn.h>
#include <exception>
#include <fcntl.h>
#include <future>
#include <istream>
#include <streambuf>
#include <locale.h>
#include <locale>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <sys/epoll.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wctype.h>
#define X extern "C" __attribute__((visibility("default")))
#define H extern "C" __attribute__((visibility("hidden")))
extern "C" {
extern const unsigned dw_ninits, dw_inits[];
extern char eng_base[];
extern const char *dw_tls_tmpl;
extern const unsigned long dw_tls_size;
int __cxa_thread_atexit_impl(void (*)(void *), void *, void *);
extern void *__dso_handle;
int __xpg_strerror_r(int, char *, size_t);
}

// ---------- 未支持的符号 ----------
H void dw_unsupported() {
  fprintf(stderr, "[wxmac] 调用了不支持的 macOS 接口，返回地址 e+%#lx\n",
          (long)((char *)__builtin_return_address(0) - eng_base));
  abort();
}

// ---------- errno ----------
static int to_darwin(int e) {
  switch (e) {
  case EAGAIN: return 35;
  case EDEADLK: return 11;
  case ENAMETOOLONG: return 63;
  case ENOTEMPTY: return 66;
  case ENOSYS: return 78;
  case ELOOP: return 62;
  case EINPROGRESS: return 36;
  case ETIMEDOUT: return 60;
  case ECONNREFUSED: return 61;
  case EOVERFLOW: return 84;
  case EILSEQ: return 92;
  case ENOTSUP: return 45;
  case ENOLCK: return 77;
  default: return e;
  }
}

static int from_darwin(int e) {
  switch (e) {
  case 35: return EAGAIN;
  case 11: return EDEADLK;
  case 63: return ENAMETOOLONG;
  case 66: return ENOTEMPTY;
  case 78: return ENOSYS;
  case 60: return ETIMEDOUT;
  case 61: return ECONNREFUSED;
  case 84: return EOVERFLOW;
  case 45: return ENOTSUP;
  default: return e;
  }
}

static thread_local int t_errno;

H int *dw___error() {
  if (errno) {
    t_errno = to_darwin(errno);
    errno = 0;
  }
  return &t_errno;
}

H char *dw_strerror(int e) { return strerror(from_darwin(e)); }

H int dw_strerror_r(int e, char *b, size_t n) { return __xpg_strerror_r(from_darwin(e), b, n); }

// ---------- pthread：Darwin 静态初始值 -> glibc（导出同名符号，libc++ 内部也走这里） ----------
#define REAL(n, v)                                                                                           \
  static decltype(&n) r_##n;                                                                                 \
  __attribute__((noinline)) static decltype(&n) get_##n() {                                                  \
    if (!r_##n) r_##n = (decltype(&n))dlvsym(RTLD_NEXT, #n, v);                                              \
    return r_##n;                                                                                            \
  }

REAL(pthread_mutex_lock, "GLIBC_2.2.5")
REAL(pthread_mutex_trylock, "GLIBC_2.34") REAL(pthread_mutex_unlock, "GLIBC_2.2.5")
    REAL(pthread_mutex_destroy, "GLIBC_2.2.5") REAL(pthread_cond_wait, "GLIBC_2.3.2")
        REAL(pthread_cond_timedwait, "GLIBC_2.3.2") REAL(pthread_cond_signal, "GLIBC_2.3.2")
            REAL(pthread_cond_broadcast, "GLIBC_2.3.2") REAL(pthread_cond_destroy, "GLIBC_2.3.2")
                REAL(pthread_once, "GLIBC_2.34") REAL(pthread_rwlock_rdlock, "GLIBC_2.34")
                    REAL(pthread_rwlock_wrlock, "GLIBC_2.34")
                        REAL(pthread_rwlock_unlock, "GLIBC_2.34") template <class T>
                        static T *norm(T *p, int sig) {
  int *w = (int *)p;
  if (__builtin_expect(__atomic_load_n(w, __ATOMIC_ACQUIRE) == sig, 0))
    __atomic_compare_exchange_n(w, &sig, 0, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
  return p;
}

static pthread_mutex_t *nm(pthread_mutex_t *m) {
  int *w = (int *)m;
  int v = __atomic_load_n(w, __ATOMIC_ACQUIRE);
  if (__builtin_expect(v == 0x32AAABA2, 0)) {
    w[4] = PTHREAD_MUTEX_RECURSIVE;
    return norm(m, 0x32AAABA2);
  }
  return norm(m, 0x32AAABA7);
}

static pthread_cond_t *nc(pthread_cond_t *c) { return norm(c, 0x3CB0B1BB); }

X int pthread_mutex_lock(pthread_mutex_t *m) noexcept { return get_pthread_mutex_lock()(nm(m)); }

X int pthread_mutex_trylock(pthread_mutex_t *m) noexcept { return get_pthread_mutex_trylock()(nm(m)); }

X int pthread_mutex_unlock(pthread_mutex_t *m) noexcept { return get_pthread_mutex_unlock()(nm(m)); }

X int pthread_mutex_destroy(pthread_mutex_t *m) noexcept { return get_pthread_mutex_destroy()(nm(m)); }

X int pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m) {
  return get_pthread_cond_wait()(nc(c), nm(m));
}

X int pthread_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const timespec *t) {
  return get_pthread_cond_timedwait()(nc(c), nm(m), t);
}

X int pthread_cond_signal(pthread_cond_t *c) noexcept { return get_pthread_cond_signal()(nc(c)); }

X int pthread_cond_broadcast(pthread_cond_t *c) noexcept { return get_pthread_cond_broadcast()(nc(c)); }

X int pthread_cond_destroy(pthread_cond_t *c) noexcept { return get_pthread_cond_destroy()(nc(c)); }

X int pthread_once(pthread_once_t *o, void (*f)()) { return get_pthread_once()(norm(o, 0x30B1BCBA), f); }

X int pthread_rwlock_rdlock(pthread_rwlock_t *l) noexcept {
  return get_pthread_rwlock_rdlock()(norm(l, 0x2DA8B3B4));
}

X int pthread_rwlock_wrlock(pthread_rwlock_t *l) noexcept {
  return get_pthread_rwlock_wrlock()(norm(l, 0x2DA8B3B4));
}

X int pthread_rwlock_unlock(pthread_rwlock_t *l) noexcept {
  return get_pthread_rwlock_unlock()(norm(l, 0x2DA8B3B4));
}

H int dw_pthread_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const timespec *t) {
  return to_darwin(pthread_cond_timedwait(c, m, t));
}

H int dw_pthread_cond_timedwait_relative_np(pthread_cond_t *c, pthread_mutex_t *m, const timespec *d) {
  timespec t;
  clock_gettime(CLOCK_REALTIME, &t);
  t.tv_sec += d->tv_sec;
  t.tv_nsec += d->tv_nsec;
  if (t.tv_nsec >= 1000000000) t.tv_nsec -= 1000000000, t.tv_sec++;
  return dw_pthread_cond_timedwait(c, m, &t);
}

H int dw_pthread_threadid_np(pthread_t, uint64_t *id) {
  *id = gettid();
  return 0;
}

H int dw_pthread_main_np() { return gettid() == getpid(); }

H int dw_pthread_attr_setdetachstate(pthread_attr_t *a, int s) {
  return pthread_attr_setdetachstate(a, s == 2 ? PTHREAD_CREATE_DETACHED : PTHREAD_CREATE_JOINABLE);
}

// ---------- 线程局部变量（Mach-O TLV）：入口 rdi=描述符，只许改 rax ----------
static thread_local char *t_tlv;

H char *dw_tlv_block() {
  if (!t_tlv) {
    t_tlv = (char *)aligned_alloc(64, (dw_tls_size + 63) & ~63ul);
    memcpy(t_tlv, dw_tls_tmpl, dw_tls_size);
    __cxa_thread_atexit_impl(
        [](void *p) {
          free(p);
          t_tlv = nullptr;
        },
        t_tlv, &__dso_handle);
  }
  return t_tlv;
}

asm(R"(.text
.globl dw__tlv_bootstrap
.hidden dw__tlv_bootstrap
.type dw__tlv_bootstrap,@function
dw__tlv_bootstrap:
.cfi_startproc
 pushq %rbp
.cfi_def_cfa_offset 16
.cfi_offset %rbp,-16
 movq %rsp,%rbp
.cfi_def_cfa_register %rbp
 pushq %rcx; pushq %rdx; pushq %rsi; pushq %rdi; pushq %r8; pushq %r9; pushq %r10; pushq %r11
 andq $-64,%rsp
 subq $576,%rsp
 fxsave64 (%rsp)
 call dw_tlv_block
 fxrstor64 (%rsp)
 leaq -64(%rbp),%rsp
 popq %r11; popq %r10; popq %r9; popq %r8; popq %rdi; popq %rsi; popq %rdx; popq %rcx
 addq 16(%rdi),%rax
 popq %rbp
.cfi_def_cfa %rsp,8
 ret
.cfi_endproc
.globl dw____chkstk_darwin
.hidden dw____chkstk_darwin
dw____chkstk_darwin: ret
.globl dw_setjmp
.hidden dw_setjmp
dw_setjmp: movq %rbx,(%rdi); movq %rbp,8(%rdi); movq %r12,16(%rdi); movq %r13,24(%rdi); movq %r14,32(%rdi); movq %r15,40(%rdi)
 leaq 8(%rsp),%rax; movq %rax,48(%rdi); movq (%rsp),%rax; movq %rax,56(%rdi); xorl %eax,%eax; ret
.globl dw_longjmp
.hidden dw_longjmp
dw_longjmp: movl %esi,%eax; testl %eax,%eax; jnz 1f; incl %eax
1: movq (%rdi),%rbx; movq 8(%rdi),%rbp; movq 16(%rdi),%r12; movq 24(%rdi),%r13; movq 32(%rdi),%r14; movq 40(%rdi),%r15; movq 48(%rdi),%rsp; jmpq *56(%rdi)
)");

H void dw__tlv_atexit(void (*f)(void *), void *o) { __cxa_thread_atexit_impl(f, o, &__dso_handle); }

// ---------- 小函数 ----------
H unsigned __int128 dw___udivti3(unsigned __int128 a, unsigned __int128 b) { return a / b; }

H unsigned __int128 dw___umodti3(unsigned __int128 a, unsigned __int128 b) { return a % b; }

H unsigned long dw___stack_chk_guard;
unsigned long dw___stack_chk_guard = 0x595e9fbd94fda766;
H FILE *dw___stderrp, *dw___stdoutp;
FILE *dw___stderrp, *dw___stdoutp;

H void dw_memset_pattern16(void *b, const void *p, size_t n) {
  char *d = (char *)b;
  while (n) {
    size_t k = n < 16 ? n : 16;
    memcpy(d, p, k);
    d += k;
    n -= k;
  }
}

H double dw___exp10(double x) { return exp10(x); }

struct dd {
  double a, b;
};

H dd dw___sincos_stret(double x) {
  dd r;
  sincos(x, &r.a, &r.b);
  return r;
}

typedef float v4 __attribute__((vector_size(16)));

H v4 dw___sincosf_stret(float x) {
  v4 r = {0, 0, 0, 0};
  float s, c;
  sincosf(x, &s, &c);
  r[0] = s;
  r[1] = c;
  return r;
}

H int dw___darwin_check_fd_set_overflow(int n, const void *, int) { return n >= 0 && n < 1024; }

H locale_t dw_newlocale(int, const char *, locale_t) {
  static locale_t c = newlocale(LC_ALL_MASK, "C", 0);
  return c;
}

H double dw_strtod_l(const char *s, char **e, locale_t) { return strtod_l(s, e, dw_newlocale(0, 0, 0)); }

H void (*dw_signal(int, void (*)(int)))(int) { return SIG_DFL; }

H int dw_pthread_sigmask(int, const void *, void *o) {
  if (o) *(uint32_t *)o = 0;
  return 0;
}

H int dw_sigprocmask(int h, const void *n, void *o) { return dw_pthread_sigmask(h, n, o); }

H int dw_getrlimit(int r, rlimit *l) {
  return getrlimit(r == 8 ? RLIMIT_NOFILE : r == 3 ? RLIMIT_STACK : RLIMIT_AS, l);
}

H long dw_sysconf(int n) {
  switch (n) {
  case 29: return sysconf(_SC_PAGESIZE);
  case 57: return sysconf(_SC_NPROCESSORS_CONF);
  case 58: return sysconf(_SC_NPROCESSORS_ONLN);
  case 200: return sysconf(_SC_PHYS_PAGES);
  case 5: return sysconf(_SC_OPEN_MAX);
  default: return -1;
  }
}

H void *dw_dlsym(void *, const char *n) {
  return !strcmp(n, "__cxa_throw") ? dlsym(RTLD_DEFAULT, n) : nullptr;
} // 引擎自带的抛异常包装要找原函数

H void *dw_dlopen(const char *, int) { return nullptr; }

H FILE *dw_popen(const char *, const char *) {
  errno = EPERM;
  return nullptr;
}

H void dw_dispatch_async_f(void *, void *c, void (*f)(void *)) { f(c); }

#include <semaphore.h>

struct Sem {
  sem_t s;
};

H Sem *dw_dispatch_semaphore_create(long v) {
  auto *p = new Sem;
  sem_init(&p->s, 0, v);
  return p;
}

H long dw_dispatch_semaphore_signal(Sem *p) {
  sem_post(&p->s);
  return 0;
}

H long dw_dispatch_semaphore_wait(Sem *p, uint64_t t) {
  if (t == ~0ull) {
    while (sem_wait(&p->s)) {
    }
    return 0;
  }
  return sem_trywait(&p->s) ? 1 : 0;
}

H void dw_dispatch_release(Sem *) {}

H void dw_dispatch_apply_f(size_t n, void *, void *c, void (*f)(void *, size_t)) {
  for (size_t i = 0; i < n; i++) f(c, i);
}

H uint64_t dw_clock_gettime_nsec_np(int c) {
  timespec t;
  clock_gettime(c == 0 ? CLOCK_REALTIME : CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1000000000ull + t.tv_nsec;
}

H int dw_sysctlbyname(const char *, void *, size_t *, void *, size_t) {
  errno = ENOENT;
  return -1;
}

H char dw__dispatch_main_q[64];
char dw__dispatch_main_q[64];

// ---------- 字符分类 ----------
struct RuneLocale {
  char magic[8], enc[32];
  void *a, *b;
  int invalid;
  uint32_t type[256];
  int lower[256], upper[256];
  char rest[512];
};

H RuneLocale dw__DefaultRuneLocale;
RuneLocale dw__DefaultRuneLocale;

static uint32_t dmask(int c) {
  uint32_t m = 0;
  if (c > 127) return 0;
  if (isalpha(c)) m |= 0x100;
  if (iscntrl(c)) m |= 0x200;
  if (isdigit(c)) m |= 0x400 | (c - '0');
  if (isgraph(c)) m |= 0x800;
  if (islower(c)) m |= 0x1000;
  if (ispunct(c)) m |= 0x2000 | (strchr("", c) ? 0 : 0);
  if (isspace(c)) m |= 0x4000;
  if (isupper(c)) m |= 0x8000;
  if (isxdigit(c)) m |= 0x10000 | (isdigit(c) ? 0 : (c | 32) - 'a' + 10);
  if (c == ' ' || c == '\t') m |= 0x20000;
  if (isprint(c)) m |= 0x40000;
  return m;
}

H int dw___maskrune(int c, unsigned long f) {
  if ((unsigned)c < 256) return dw__DefaultRuneLocale.type[c] & f;
  uint32_t m = 0;
  if (iswalpha(c)) m |= 0x100;
  if (iswgraph(c)) m |= 0x800;
  if (iswlower(c)) m |= 0x1000;
  if (iswpunct(c)) m |= 0x2000;
  if (iswspace(c)) m |= 0x4000;
  if (iswupper(c)) m |= 0x8000;
  if (iswprint(c)) m |= 0x40000;
  return m & f;
}

H int dw___tolower(int c) { return towlower(c); }

H int dw___toupper(int c) { return towupper(c); }

struct CtypeLayout {
  void *vt;
  long own;
  const void *tab;
  bool del;
};

extern "C" const std::locale::facet *
real_use_facet(const std::locale *, std::locale::id &) __asm__("_ZNKSt3__16locale9use_facetERNS0_2idE");

H const void *dw__ZNKSt3__16locale9use_facetERNS0_2idE(const std::locale *l, std::locale::id &i) {
  const void *f = real_use_facet(l, i);
  if (&i != &std::ctype<char>::id) return f;
  static CtypeLayout m = [&] {
    CtypeLayout x = *(const CtypeLayout *)f;
    x.tab = dw__DefaultRuneLocale.type;
    x.del = false;
    return x;
  }();
  return &m;
}

H void
dw__ZNSt3__113random_deviceC1ERKNS_12basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE(void *,
                                                                                           const void *) {}

H void dw__ZNSt3__113random_deviceD1Ev(void *) {}

H unsigned dw__ZNSt3__113random_deviceclEv(void *) {
  unsigned v;
  if (getentropy(&v, 4)) abort();
  return v;
}

// ---------- 文件 ----------
H int dw_open(const char *p, int f, int mode) {
  static const int m[][2] = {{4, O_NONBLOCK},     {8, O_APPEND},           {0x80, O_SYNC},
                             {0x100, O_NOFOLLOW}, {0x200, O_CREAT},        {0x400, O_TRUNC},
                             {0x800, O_EXCL},     {0x100000, O_DIRECTORY}, {0x1000000, O_CLOEXEC}};
  int o = f & 3;
  for (auto &x : m)
    if (f & x[0]) o |= x[1];
  return open(p, o, mode);
}

struct dflock {
  int64_t start, len;
  int pid;
  short type, whence;
};

H int dw_fcntl(int fd, int c, long a) {
  switch (c) {
  case 0:
  case 1:
  case 2: return fcntl(fd, c, a);
  case 3: {
    int f = fcntl(fd, F_GETFL);
    return f < 0 ? f : (f & 3) | (f & O_NONBLOCK ? 4 : 0) | (f & O_APPEND ? 8 : 0);
  }
  case 4: return fcntl(fd, F_SETFL, (a & 4 ? O_NONBLOCK : 0) | (a & 8 ? O_APPEND : 0));
  case 7:
  case 8:
  case 9: {
    auto *d = (dflock *)a;
    struct flock l = {};
    l.l_type = d->type == 1 ? F_RDLCK : d->type == 3 ? F_WRLCK : F_UNLCK;
    l.l_whence = d->whence;
    l.l_start = d->start;
    l.l_len = d->len;
    int r = fcntl(fd, c == 7 ? F_GETLK : c == 8 ? F_SETLK : F_SETLKW, &l);
    if (c == 7 && !r) d->type = l.l_type == F_RDLCK ? 1 : l.l_type == F_WRLCK ? 3 : 2, d->pid = l.l_pid;
    return r;
  }
  case 51:
  case 85: return fdatasync(fd);
  case 50: {
    char b[64];
    snprintf(b, 64, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(b, (char *)a, 1023);
    if (n < 0) return -1;
    ((char *)a)[n] = 0;
    return 0;
  }
  default: return 0;
  }
}

H void *dw_mmap(void *p, size_t n, int pr, int f, int fd, off_t o) {
  return mmap(p, n, pr, (f & 0x13) | (f & 0x40 ? MAP_NORESERVE : 0) | (f & 0x1000 ? MAP_ANONYMOUS : 0),
              f & 0x1000 ? -1 : fd, o);
}

H int dw_madvise(void *p, size_t n, int a) { return a <= 4 ? madvise(p, n, a) : 0; }

struct dstat {
  int dev;
  uint16_t mode, nlink;
  uint64_t ino;
  uint32_t uid, gid;
  int rdev, pad;
  timespec a, m, c, b;
  int64_t size, blocks;
  int blksize;
  uint32_t flags, gen;
  int sp;
  int64_t q[2];
};

static_assert(sizeof(dstat) == 144);

static int cv(int r, const struct stat &s, dstat *d) {
  if (r) return r;
  memset(d, 0, sizeof *d);
  d->dev = s.st_dev;
  d->mode = s.st_mode;
  d->nlink = s.st_nlink;
  d->ino = s.st_ino;
  d->uid = s.st_uid;
  d->gid = s.st_gid;
  d->a = s.st_atim;
  d->m = s.st_mtim;
  d->c = d->b = s.st_ctim;
  d->size = s.st_size;
  d->blocks = s.st_blocks;
  d->blksize = s.st_blksize;
  return 0;
}

H int dw_stat_INODE64(const char *p, dstat *d) {
  struct stat s;
  return cv(stat(p, &s), s, d);
}

H int dw_fstat_INODE64(int f, dstat *d) {
  struct stat s;
  return cv(fstat(f, &s), s, d);
}

H DIR *dw_opendir_INODE64(const char *p) { return opendir(p); }

struct ddirent {
  uint64_t ino, off;
  uint16_t reclen, namlen;
  uint8_t type;
  char name[1024];
};

H ddirent *dw_readdir_INODE64(DIR *d) {
  static thread_local ddirent r;
  dirent *e = readdir(d);
  if (!e) return nullptr;
  r.ino = e->d_ino;
  r.type = e->d_type;
  r.namlen = strlen(e->d_name);
  r.reclen = sizeof r;
  strcpy(r.name, e->d_name);
  return &r;
}

// ---------- 网络：全部离线 ----------
#define OFF(n)                                                                                               \
  H int dw_##n() {                                                                                           \
    errno = ENETDOWN;                                                                                        \
    return -1;                                                                                               \
  }

OFF(socket)
OFF(connect) OFF(bind) OFF(send) OFF(recv) OFF(getifaddrs) OFF(select_1050) H int dw_getaddrinfo() {
  return 8;
}

// ---------- kqueue（asio 用来唤醒和等定时器）：用 epoll 表达读/写事件和超时 ----------
struct kev {
  uintptr_t ident;
  int16_t filter;
  uint16_t flags;
  uint32_t fflags;
  intptr_t data;
  void *udata;
};

static_assert(sizeof(kev) == 32);

struct KqFd {
  uint32_t ev;
  void *ud;
};

static pthread_mutex_t kq_mu = PTHREAD_MUTEX_INITIALIZER;
static KqFd kq_tab[1024];

H int dw_kqueue() { return epoll_create1(EPOLL_CLOEXEC); }

H int dw_kevent(int kq, const kev *ch, int nch, kev *out, int nout, const timespec *to) {
  pthread_mutex_lock(&kq_mu);
  for (int i = 0; i < nch; i++) {
    unsigned fd = ch[i].ident;
    if (fd >= 1024) continue;
    KqFd &k = kq_tab[fd];
    uint32_t b = ch[i].filter == -1 ? EPOLLIN : ch[i].filter == -2 ? EPOLLOUT : 0, old = k.ev;
    if (!b) continue;
    if (ch[i].flags & 2)
      k.ev &= ~b;
    else if (ch[i].flags & 1)
      k.ev |= b | (ch[i].flags & 0x20 ? EPOLLET : 0), k.ud = ch[i].udata;
    epoll_event e = {k.ev, {.fd = (int)fd}};
    if (!(k.ev & 5)) {
      k.ev = 0;
      epoll_ctl(kq, EPOLL_CTL_DEL, fd, &e);
    } else if (epoll_ctl(kq, old & 5 ? EPOLL_CTL_MOD : EPOLL_CTL_ADD, fd, &e))
      epoll_ctl(kq, EPOLL_CTL_ADD, fd, &e);
  }
  pthread_mutex_unlock(&kq_mu);
  if (!nout) return 0;
  epoll_event ev[64];
  int n;
  do n = epoll_pwait2(kq, ev, nout / 2 < 1 ? 1 : nout / 2 > 64 ? 64 : nout / 2, to, nullptr);
  while (n < 0 && errno == EINTR);
  int r = 0;
  pthread_mutex_lock(&kq_mu);
  for (int i = 0; i < n; i++) {
    int fd = ev[i].data.fd;
    uint16_t fl = ev[i].events & (EPOLLHUP | EPOLLERR) ? 0x8000 : 0;
    if (ev[i].events & (EPOLLIN | EPOLLHUP | EPOLLERR) && r < nout)
      out[r++] = {(uintptr_t)fd, -1, fl, 0, 1, kq_tab[fd].ud};
    if (ev[i].events & EPOLLOUT && r < nout) out[r++] = {(uintptr_t)fd, -2, fl, 0, 1, kq_tab[fd].ud};
  }
  pthread_mutex_unlock(&kq_mu);
  return r < 0 ? -1 : n < 0 ? -1 : r;
}

// 引擎的业务请求：由宿主进程决定怎么发（wxnative_set_net），没设置就是离线
typedef void (*net_done)(void *user, int task, int err, const void *resp, int len);
static int (*g_net)(int cmd, int sub, const void *body, int len, unsigned timeout_ms, void *user,
                    net_done cb);
static void (*g_net_init)(void *user, void (*cb)(void *, int));

X void wxnative_set_net(decltype(g_net) send, decltype(g_net_init) init) {
  g_net = send;
  g_net_init = init;
}

H void *dw_create_net_api_context() {
  static int c;
  return &c;
}

H int dw_destroy_net_api_context(void *) { return 0; }

H int dw_net_initialize(void *, void *, void *user, void (*cb)(void *, int)) {
  if (g_net_init) g_net_init(user, cb);
  return 0;
}

H int dw_net_start_task_with_option(void *, int cmd, int sub, const void *body, int len, const void *opt,
                                    void *user, net_done cb) {
  return g_net && len >= 0 ? g_net(cmd, sub, body, len, opt ? *(const unsigned *)opt : 5000, user, cb) : -1;
}

H int dw_net_start_custom_host_ws_task_with_auth() { return -1; }

// 官方联网代码的 WebSocket 出口：由网络进程提供实现（wxnative_set_ws），没设置就是离线
static struct {
  int (*connect)(void *, void *, void *, void *, void *, void *, void *, void *);
  int (*send)(void *, unsigned, void *, size_t, int, int);
  int (*close)(void *, unsigned, int, void *);
} g_ws;

X void wxnative_set_ws(decltype(g_ws.connect) c, decltype(g_ws.send) s, decltype(g_ws.close) x) {
  g_ws = {c, s, x};
}

H int dw_wcwss_connect_socket(void *cb, void *group, void *id, void *url, void *hdr, void *a, void *cfg,
                              void *b) {
  return g_ws.connect ? g_ws.connect(cb, group, id, url, hdr, a, cfg, b) : -1;
}

H int dw_wcwss_send_socket_message(void *group, unsigned id, void *d, size_t n, int bin, int f) {
  return g_ws.send ? g_ws.send(group, id, d, n, bin, f) : -1;
}

H int dw_wcwss_close_socket(void *group, unsigned id, int code, void *reason) {
  return g_ws.close ? g_ws.close(group, id, code, reason) : -1;
}

H int dw_wcwss_uninit() { return 0; }

// ---------- CoreFoundation：只有取时区名用到 ----------
static const char *tzname_() {
  static char b[256];
  if (!*b) {
    ssize_t n = readlink("/etc/localtime", b, 255);
    const char *p = n > 0 ? strstr(b, "zoneinfo/") : 0;
    memmove(b, p ? p + 9 : "Asia/Shanghai", p ? strlen(p + 9) + 1 : 14);
  }
  return b;
}

H const void *dw_CFTimeZoneCopyDefault() { return tzname_(); }

H const void *dw_CFTimeZoneGetName(const void *t) { return t; }

H long dw_CFStringGetLength(const char *s) { return strlen(s); }

H long dw_CFStringGetMaximumSizeForEncoding(long n, unsigned) { return n * 3; }

H unsigned char dw_CFStringGetCString(const char *s, char *b, long n, unsigned) {
  if ((long)strlen(s) >= n) return 0;
  strcpy(b, s);
  return 1;
}

H void dw_CFRelease(const void *) {}

// ---------- std::future 共享状态：Darwin 的 mutex 是 64 字节，后面的偏移都不同 ----------
struct St {
  virtual ~St() {
    pthread_cond_destroy(&c);
    pthread_mutex_destroy((pthread_mutex_t *)m);
  }

  virtual void zero() noexcept { delete this; }

  virtual void exec() { throw std::future_error(std::future_errc::no_state); }

  long own = 0;
  std::exception_ptr ex;
  alignas(8) char m[64] = {};
  pthread_cond_t c = PTHREAD_COND_INITIALIZER;
  unsigned st = 0;

  void lock() { pthread_mutex_lock((pthread_mutex_t *)m); }

  void unlock() { pthread_mutex_unlock((pthread_mutex_t *)m); }

  void add() { __atomic_add_fetch(&own, 1, __ATOMIC_RELAXED); }

  void rel() {
    if (__atomic_add_fetch(&own, -1, __ATOMIC_ACQ_REL) == -1) zero();
  }

  void wait() {
    lock();
    while (!(st & 4)) {
      if (st & 8) {
        st &= ~8u;
        unlock();
        exec();
        lock();
      } else
        pthread_cond_wait(&c, (pthread_mutex_t *)m);
    }
    unlock();
  }
};

static_assert(sizeof(St) == 144);

[[noreturn]] static void fe(std::future_errc e) { throw std::future_error(e); }

H void dw__ZNSt3__117__assoc_sub_state4waitEv(St *s) { s->wait(); }

H void dw__ZNSt3__117__assoc_sub_state16__on_zero_sharedEv(St *s) { delete s; }

H void dw__ZNSt3__117__assoc_sub_state9__executeEv(St *) { fe(std::future_errc::no_state); }

H void dw__ZNSt3__17promiseIvEC1Ev(St **p) { *p = new St; }

H void dw__ZNSt3__17promiseIvED1Ev(St **p) {
  if (St *s = *p) {
    if (!(s->st & 1) && !s->ex && s->own > 0) {
      s->lock();
      s->ex = std::make_exception_ptr(std::future_error(std::future_errc::broken_promise));
      s->st |= 4;
      pthread_cond_broadcast(&s->c);
      s->unlock();
    }
    s->rel();
  }
}

H void dw__ZNSt3__17promiseIvE9set_valueEv(St **p) {
  St *s = *p;
  if (!s) fe(std::future_errc::no_state);
  s->lock();
  if ((s->st & 1) || s->ex) {
    s->unlock();
    fe(std::future_errc::promise_already_satisfied);
  }
  s->st |= 5;
  pthread_cond_broadcast(&s->c);
  s->unlock();
}

H void dw__ZNSt3__17promiseIvE13set_exceptionESt13exception_ptr(St **p, std::exception_ptr *e) {
  St *s = *p;
  if (!s) fe(std::future_errc::no_state);
  s->lock();
  s->ex = *e;
  s->st |= 4;
  pthread_cond_broadcast(&s->c);
  s->unlock();
}

H St **dw__ZNSt3__17promiseIvE10get_futureEv(St **ret, St **p) {
  St *s = *p;
  if (!s) fe(std::future_errc::no_state);
  s->lock();
  if (s->st & 2) {
    s->unlock();
    fe(std::future_errc::future_already_retrieved);
  }
  s->add();
  s->st |= 2;
  s->unlock();
  *ret = s;
  return ret;
}

H void dw__ZNSt3__16futureIvED1Ev(St **f) {
  if (*f) (*f)->rel();
}

H void dw__ZNSt3__16futureIvE3getEv(St **f) {
  St *s = *f;
  *f = nullptr;

  struct G {
    St *s;

    ~G() { s->rel(); }
  } g{s};

  s->wait();
  if (s->ex) std::rethrow_exception(s->ex);
}

// ---------- std::shared_mutex：析构在引擎里内联，布局必须是 Darwin 的（mutex 64 字节） ----------
struct SM {
  alignas(8) char m[64];
  pthread_cond_t g1, g2;
  unsigned st;
  static constexpr unsigned W = 1u << 31, R = ~W;

  void lk() { pthread_mutex_lock((pthread_mutex_t *)m); }

  void ul() { pthread_mutex_unlock((pthread_mutex_t *)m); }

  void wait(pthread_cond_t &c) { pthread_cond_wait(&c, (pthread_mutex_t *)m); }
};

static_assert(offsetof(SM, g1) == 0x40 && offsetof(SM, g2) == 0x70 && offsetof(SM, st) == 0xa0);

H void dw__ZNSt3__119__shared_mutex_baseC1Ev(SM *s) { memset((void *)s, 0, 0xa4); }

H void dw__ZNSt3__119__shared_mutex_base4lockEv(SM *s) {
  s->lk();
  while (s->st & SM::W) s->wait(s->g1);
  s->st |= SM::W;
  while (s->st & SM::R) s->wait(s->g2);
  s->ul();
}

H bool dw__ZNSt3__119__shared_mutex_base8try_lockEv(SM *s) {
  s->lk();
  bool ok = !s->st;
  if (ok) s->st = SM::W;
  s->ul();
  return ok;
}

H void dw__ZNSt3__119__shared_mutex_base6unlockEv(SM *s) {
  s->lk();
  s->st = 0;
  pthread_cond_broadcast(&s->g1);
  s->ul();
}

H void dw__ZNSt3__119__shared_mutex_base11lock_sharedEv(SM *s) {
  s->lk();
  while ((s->st & SM::W) || (s->st & SM::R) == SM::R) s->wait(s->g1);
  s->st++;
  s->ul();
}

H bool dw__ZNSt3__119__shared_mutex_base15try_lock_sharedEv(SM *s) {
  s->lk();
  bool ok = !(s->st & SM::W) && (s->st & SM::R) != SM::R;
  if (ok) s->st++;
  s->ul();
  return ok;
}

H void dw__ZNSt3__119__shared_mutex_base13unlock_sharedEv(SM *s) {
  s->lk();
  unsigned n = (s->st & SM::R) - 1;
  s->st = (s->st & SM::W) | n;
  if (s->st & SM::W) {
    if (!n) pthread_cond_signal(&s->g2);
  } else if (n == SM::R - 1)
    pthread_cond_signal(&s->g1);
  s->ul();
}

// ---------- 流定位：fpos 里的 mbstate_t 在 Darwin 是 128 字节，返回方式和 Linux 不同；引擎的
// filebuf/stringbuf 都是 Darwin 布局 ----------
struct Fpos {
  char st[128];
  long long off;
};

static_assert(sizeof(Fpos) == 136);

static Fpos bad_pos() {
  Fpos r{};
  r.off = -1;
  return r;
}

static Fpos seekoff(std::streambuf *b, long long off, int dir, unsigned which) {
  return (*(Fpos(***)(std::streambuf *, long long, int, unsigned))b)[4](b, off, dir, which);
} // 虚表：析构x2、imbue、setbuf、seekoff

H std::istream &
dw__ZNSt3__113basic_istreamIcNS_11char_traitsIcEEE5seekgExNS_8ios_base7seekdirE(std::istream &s,
                                                                                long long off, int dir) {
  s.clear(s.rdstate() & ~std::ios::eofbit);
  std::istream::sentry ok(s, true);
  if (!s.fail() && seekoff(s.rdbuf(), off, dir, std::ios::in).off == -1) s.setstate(std::ios::failbit);
  return s;
}

H Fpos dw__ZNSt3__113basic_istreamIcNS_11char_traitsIcEEE5tellgEv(std::istream &s) {
  std::istream::sentry ok(s, true);
  return s.fail() ? bad_pos() : seekoff(s.rdbuf(), 0, std::ios::cur, std::ios::in);
}

H Fpos dw__ZNSt3__115basic_streambufIcNS_11char_traitsIcEEE7seekoffExNS_8ios_base7seekdirEj(void *, long long,
                                                                                            int, unsigned) {
  return bad_pos();
}

H Fpos dw__ZNSt3__115basic_streambufIcNS_11char_traitsIcEEE7seekposENS_4fposI11__mbstate_tEEj(void *, Fpos,
                                                                                              unsigned) {
  return bad_pos();
}

// ---------- 启动 ----------
H void dw_early_init() {
  dw___stderrp = stderr;
  dw___stdoutp = stdout;
  for (int c = 0; c < 256; c++)
    dw__DefaultRuneLocale.type[c] = dmask(c), dw__DefaultRuneLocale.lower[c] = c < 128 ? tolower(c) : c,
    dw__DefaultRuneLocale.upper[c] = c < 128 ? toupper(c) : c;
  bool v = getenv("WXMAC_TRACE_INIT");
  for (unsigned i = 0; i < dw_ninits; i++) {
    if (v) fprintf(stderr, "init %u e+%#x\n", i, dw_inits[i]);
    ((void (*)(int, char **, char **, char **))(eng_base + dw_inits[i]))(0, nullptr, environ, nullptr);
  }
}
