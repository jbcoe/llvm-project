// RUN: %check_clang_tidy -std=c++20-or-later %s pybind-cast-in-lock %t

namespace std {
struct defer_lock_t {};
inline constexpr defer_lock_t defer_lock{};
struct try_to_lock_t {};
inline constexpr try_to_lock_t try_to_lock{};

template <typename T>
class lock_guard {
public:
  explicit lock_guard(T &);
  ~lock_guard();
};

template <typename T>
class unique_lock {
public:
  unique_lock();
  explicit unique_lock(T &);
  unique_lock(T &, defer_lock_t);
  unique_lock(T &, try_to_lock_t);
  ~unique_lock();
  explicit operator bool() const;
  void lock();
  void unlock();
};

template <typename... Ts>
class scoped_lock {
public:
  explicit scoped_lock(Ts &...);
  ~scoped_lock();
};

template <typename Mutex>
class shared_lock {
public:
  explicit shared_lock(Mutex &);
  ~shared_lock();
};

class mutex {};
} // namespace std

namespace absl {
class Mutex {};
class [[clang::scoped_lockable]] MutexLock {
public:
  explicit MutexLock(Mutex *);
  ~MutexLock();
};
class ReaderMutexLock {
public:
  explicit ReaderMutexLock(Mutex *);
  ~ReaderMutexLock();
};
class WriterMutexLock {
public:
  explicit WriterMutexLock(Mutex *);
  ~WriterMutexLock();
};
class [[clang::scoped_lockable]] ReleasableMutexLock {
public:
  explicit ReleasableMutexLock(Mutex *);
  ~ReleasableMutexLock();
  void Release();
};
} // namespace absl

class [[clang::scoped_lockable]] CustomScopedLock {
public:
  CustomScopedLock();
  ~CustomScopedLock();
};

namespace pybind11 {
class handle {
public:
  template <typename T>
  T cast() const;
  explicit operator bool() const;
};

class object : public handle {};

enum class return_value_policy {
  reference,
  take_ownership,
  copy
};

template <typename T>
object cast(T &&, return_value_policy = return_value_policy::copy);

struct gil_scoped_release {};

} // namespace pybind11

namespace other {
template <typename T>
int cast(T &&);
} // namespace other

namespace mock::pybind11 {
template <typename T>
int cast(T &&);
} // namespace mock::pybind11

namespace py = pybind11;

std::mutex &get_std_mutex();
absl::Mutex &get_absl_mutex();
void Consume(py::object);

struct ErrorSpace {
  static const ErrorSpace *Find(const char *);
  static const ErrorSpace *CanonicalErrorSpace();
};

void test_std_lock_guard(int x) {
  std::lock_guard<std::mutex> lock(get_std_mutex());
  // CHECK-MESSAGES: :[[@LINE+1]]:3: warning: do not call 'pybind11::cast' while holding lock 'lock'; release the lock before converting Python objects to avoid deadlocks with the Python garbage collector [pybind-cast-in-lock]
  py::cast(x);
  // CHECK-MESSAGES: :[[@LINE-3]]:31: note: lock 'lock' acquired here
}

void test_std_unique_lock(int x) {
  std::unique_lock<std::mutex> u_lock(get_std_mutex());
  // CHECK-MESSAGES: :[[@LINE+1]]:14: warning: do not call 'pybind11::cast' while holding lock 'u_lock'; release the lock before converting Python objects to avoid deadlocks with the Python garbage collector [pybind-cast-in-lock]
  auto res = py::cast(x);
  // CHECK-MESSAGES: :[[@LINE-3]]:32: note: lock 'u_lock' acquired here
}

void test_std_scoped_lock(int x) {
  std::scoped_lock<std::mutex> s_lock(get_std_mutex());
  // CHECK-MESSAGES: :[[@LINE+1]]:3: warning: do not call 'pybind11::cast' while holding lock 's_lock'; release the lock before converting Python objects to avoid deadlocks with the Python garbage collector [pybind-cast-in-lock]
  pybind11::cast(x);
  // CHECK-MESSAGES: :[[@LINE-3]]:32: note: lock 's_lock' acquired here
}

void test_std_shared_lock(int x) {
  std::shared_lock<std::mutex> s_lock(get_std_mutex());
  // CHECK-MESSAGES: :[[@LINE+1]]:3: warning: do not call 'pybind11::cast' while holding lock 's_lock'; release the lock before converting Python objects to avoid deadlocks with the Python garbage collector [pybind-cast-in-lock]
  py::cast(x);
  // CHECK-MESSAGES: :[[@LINE-3]]:32: note: lock 's_lock' acquired here
}

py::object test_absl_mutex_lock(const char *name) {
  absl::MutexLock lock(&get_absl_mutex());
  // CHECK-MESSAGES: :[[@LINE+1]]:10: warning: do not call 'pybind11::cast' while holding lock 'lock'; release the lock before converting Python objects to avoid deadlocks with the Python garbage collector [pybind-cast-in-lock]
  return py::cast(ErrorSpace::Find(name), py::return_value_policy::reference);
  // CHECK-MESSAGES: :[[@LINE-3]]:19: note: lock 'lock' acquired here
}

py::object test_absl_reader_mutex_lock(const char *name) {
  absl::ReaderMutexLock rlock(&get_absl_mutex());
  // CHECK-MESSAGES: :[[@LINE+1]]:10: warning: do not call 'pybind11::cast' while holding lock 'rlock'; release the lock before converting Python objects to avoid deadlocks with the Python garbage collector [pybind-cast-in-lock]
  return py::cast(ErrorSpace::Find(name), py::return_value_policy::reference);
  // CHECK-MESSAGES: :[[@LINE-3]]:25: note: lock 'rlock' acquired here
}

py::object test_absl_writer_mutex_lock(const char *name) {
  absl::WriterMutexLock wlock(&get_absl_mutex());
  // CHECK-MESSAGES: :[[@LINE+1]]:10: warning: do not call 'pybind11::cast' while holding lock 'wlock'; release the lock before converting Python objects to avoid deadlocks with the Python garbage collector [pybind-cast-in-lock]
  return py::cast(ErrorSpace::Find(name), py::return_value_policy::reference);
  // CHECK-MESSAGES: :[[@LINE-3]]:25: note: lock 'wlock' acquired here
}

void test_member_cast(py::handle h) {
  std::lock_guard<std::mutex> lock(get_std_mutex());
  // CHECK-MESSAGES: :[[@LINE+1]]:5: warning: do not call 'pybind11::handle::cast' while holding lock 'lock'; release the lock before converting Python objects to avoid deadlocks with the Python garbage collector [pybind-cast-in-lock]
  h.cast<int>();
  // CHECK-MESSAGES: :[[@LINE-3]]:31: note: lock 'lock' acquired here
}

void test_reference_to_lock_guard(std::lock_guard<std::mutex> &lock, int x) {
  std::lock_guard<std::mutex> &ref = lock;
  // CHECK-MESSAGES: :[[@LINE+1]]:3: warning: do not call 'pybind11::cast' while holding lock 'ref'; release the lock before converting Python objects to avoid deadlocks with the Python garbage collector [pybind-cast-in-lock]
  py::cast(x);
  // CHECK-MESSAGES: :[[@LINE-3]]:32: note: lock 'ref' acquired here
}

void test_custom_scoped_lockable(int x) {
  CustomScopedLock custom_lock;
  // CHECK-MESSAGES: :[[@LINE+1]]:3: warning: do not call 'pybind11::cast' while holding lock 'custom_lock'; release the lock before converting Python objects to avoid deadlocks with the Python garbage collector [pybind-cast-in-lock]
  py::cast(x);
  // CHECK-MESSAGES: :[[@LINE-3]]:20: note: lock 'custom_lock' acquired here
}

void test_if_init_cond(int x) {
  if (std::lock_guard<std::mutex> lock(get_std_mutex()); py::cast(x)) {
    // CHECK-MESSAGES: :[[@LINE-1]]:58: warning: do not call 'pybind11::cast' while holding lock 'lock'; release the lock before converting Python objects to avoid deadlocks with the Python garbage collector [pybind-cast-in-lock]
    // CHECK-MESSAGES: :[[@LINE-2]]:35: note: lock 'lock' acquired here
  }
}

void test_if_init_then(int x) {
  if (std::lock_guard<std::mutex> lock(get_std_mutex()); x > 0) {
    // CHECK-MESSAGES: :[[@LINE+1]]:5: warning: do not call 'pybind11::cast' while holding lock 'lock'; release the lock before converting Python objects to avoid deadlocks with the Python garbage collector [pybind-cast-in-lock]
    py::cast(x);
    // CHECK-MESSAGES: :[[@LINE-3]]:35: note: lock 'lock' acquired here
  }
}

void test_if_init_else(int x) {
  if (std::lock_guard<std::mutex> lock(get_std_mutex()); x > 0) {
  } else {
    // CHECK-MESSAGES: :[[@LINE+1]]:5: warning: do not call 'pybind11::cast' while holding lock 'lock'; release the lock before converting Python objects to avoid deadlocks with the Python garbage collector [pybind-cast-in-lock]
    py::cast(x);
    // CHECK-MESSAGES: :[[@LINE-4]]:35: note: lock 'lock' acquired here
  }
}

void test_switch_init(int x) {
  switch (std::lock_guard<std::mutex> lock(get_std_mutex()); x) {
  case 1:
    // CHECK-MESSAGES: :[[@LINE+1]]:5: warning: do not call 'pybind11::cast' while holding lock 'lock'; release the lock before converting Python objects to avoid deadlocks with the Python garbage collector [pybind-cast-in-lock]
    py::cast(x);
    // CHECK-MESSAGES: :[[@LINE-4]]:39: note: lock 'lock' acquired here
    break;
  default:
    break;
  }
}

void test_for_init(int x) {
  for (std::lock_guard<std::mutex> lock(get_std_mutex()); x < 10; ++x) {
    // CHECK-MESSAGES: :[[@LINE+1]]:5: warning: do not call 'pybind11::cast' while holding lock 'lock'; release the lock before converting Python objects to avoid deadlocks with the Python garbage collector [pybind-cast-in-lock]
    py::cast(x);
    // CHECK-MESSAGES: :[[@LINE-3]]:36: note: lock 'lock' acquired here
  }
}

void test_lambda_capture_init(int x) {
  std::lock_guard<std::mutex> lock(get_std_mutex());
  // CHECK-MESSAGES: :[[@LINE+1]]:19: warning: do not call 'pybind11::cast' while holding lock 'lock'; release the lock before converting Python objects to avoid deadlocks with the Python garbage collector [pybind-cast-in-lock]
  auto l = [val = py::cast(x)]() {};
  // CHECK-MESSAGES: :[[@LINE-3]]:31: note: lock 'lock' acquired here
}

void test_lambda_body(int x) {
  std::lock_guard<std::mutex> lock(get_std_mutex());
  auto l = [x]() {
    py::cast(x);
  };
}

void test_nested_pybind11_namespace(int x) {
  std::lock_guard<std::mutex> lock(get_std_mutex());
  mock::pybind11::cast(x);
}

void test_sub_expression(int x) {
  std::lock_guard<std::mutex> lock(get_std_mutex());
  // CHECK-MESSAGES: :[[@LINE+1]]:11: warning: do not call 'pybind11::cast' while holding lock 'lock'; release the lock before converting Python objects to avoid deadlocks with the Python garbage collector [pybind-cast-in-lock]
  Consume(py::cast(x));
  // CHECK-MESSAGES: :[[@LINE-3]]:31: note: lock 'lock' acquired here
}

// Recommended fix pattern: lock released before cast
py::object test_scoped_lock_released_first(const char *name) {
  const ErrorSpace *space = nullptr;
  {
    absl::MutexLock lock(&get_absl_mutex());
    space = ErrorSpace::Find(name);
  }
  return py::cast(space, py::return_value_policy::reference);
}

// Valid cases that should not warn
void test_valid_usages(int x, py::handle h) {
  py::cast(x);
  h.cast<int>();

  std::lock_guard<std::mutex> lock(get_std_mutex());
  other::cast(x);
}

namespace pybind11 {
struct gil_scoped_acquire {};
} // namespace pybind11

namespace nanobind {
struct object {};
struct gil_scoped_acquire {};
struct gil_scoped_release {};
template <typename T>
object cast(const T &);
} // namespace nanobind

void test_gil_acquire_and_nanobind_in_lock(int x) {
  std::lock_guard<std::mutex> lock(get_std_mutex());
  // CHECK-MESSAGES: :[[@LINE+1]]:26: warning: do not acquire the GIL via 'pybind11::gil_scoped_acquire' while holding lock 'lock' [pybind-cast-in-lock]
  py::gil_scoped_acquire gil;
  // CHECK-MESSAGES: :[[@LINE-3]]:31: note: lock 'lock' acquired here

  // CHECK-MESSAGES: :[[@LINE+1]]:3: warning: do not call 'nanobind::cast' while holding lock 'lock'; release the lock before converting Python objects to avoid deadlocks with the Python garbage collector [pybind-cast-in-lock]
  nanobind::cast(x);
  // CHECK-MESSAGES: :[[@LINE-7]]:31: note: lock 'lock' acquired here
}

void test_gil_acquire_temp_and_copy_init() {
  std::lock_guard<std::mutex> lock(get_std_mutex());
  // Standalone temporary should warn once.
  // CHECK-MESSAGES: :[[@LINE+1]]:3: warning: do not acquire the GIL via 'pybind11::gil_scoped_acquire' while holding lock 'lock' [pybind-cast-in-lock]
  py::gil_scoped_acquire();
  // CHECK-MESSAGES: :[[@LINE-4]]:31: note: lock 'lock' acquired here

  // Copy-initialized variable should warn once (not twice).
  // CHECK-MESSAGES: :[[@LINE+1]]:8: warning: do not acquire the GIL via 'pybind11::gil_scoped_acquire' while holding lock 'lock' [pybind-cast-in-lock]
  auto gil = py::gil_scoped_acquire();
  // CHECK-MESSAGES: :[[@LINE-9]]:31: note: lock 'lock' acquired here
  (void)gil;
}

// Releasing the GIL before acquiring the mutex establishes consistent
// mutex -> GIL lock ordering (e.g. XLA's SafeStatic) and must NOT warn.
void test_gil_released_before_lock() {
  nanobind::gil_scoped_release release_gil;
  std::lock_guard<std::mutex> lock(get_std_mutex());
  nanobind::gil_scoped_acquire acquire_gil;
  (void)release_gil;
  (void)acquire_gil;
}

void test_deferred_default_and_unlock_relock(int x) {
  std::unique_lock<std::mutex> default_lock;
  py::cast(x);

  std::unique_lock<std::mutex> deferred_lock(get_std_mutex(), std::defer_lock);
  py::cast(x);

  deferred_lock.lock();
  // CHECK-MESSAGES: :[[@LINE+1]]:3: warning: do not call 'pybind11::cast' while holding lock 'deferred_lock'; release the lock before converting Python objects to avoid deadlocks with the Python garbage collector [pybind-cast-in-lock]
  py::cast(x);
  // CHECK-MESSAGES: :[[@LINE-6]]:32: note: lock 'deferred_lock' acquired here

  deferred_lock.unlock();
  py::cast(x);
}

void test_range_for_init(int x) {
  int arr[2] = {1, 2};
  for (std::lock_guard<std::mutex> lock(get_std_mutex()); int v : arr) {
    // CHECK-MESSAGES: :[[@LINE+1]]:5: warning: do not call 'pybind11::cast' while holding lock 'lock'; release the lock before converting Python objects to avoid deadlocks with the Python garbage collector [pybind-cast-in-lock]
    py::cast(x + v);
    // CHECK-MESSAGES: :[[@LINE-3]]:36: note: lock 'lock' acquired here
  }
}

void test_inner_block_unlock(int x, bool cond) {
  std::unique_lock<std::mutex> l(get_std_mutex());
  while (cond) {
    l.unlock();
    py::cast(x);
    l.lock();
  }
}

void test_two_locks_unlock_second(int x) {
  std::lock_guard<std::mutex> a(get_std_mutex());
  std::unique_lock<std::mutex> b(get_std_mutex());
  b.unlock();
  // CHECK-MESSAGES: :[[@LINE+1]]:3: warning: do not call 'pybind11::cast' while holding lock 'a'; release the lock before converting Python objects to avoid deadlocks with the Python garbage collector [pybind-cast-in-lock]
  py::cast(x);
  // CHECK-MESSAGES: :[[@LINE-5]]:31: note: lock 'a' acquired here
}

void test_releasable_mutex_lock(int x) {
  absl::ReleasableMutexLock lock(&get_absl_mutex());
  lock.Release();
  py::cast(x);
}

void test_outer_lock_with_inner_gil_release() {
  std::lock_guard<std::mutex> outer(get_std_mutex());
  {
    py::gil_scoped_release release;
    std::lock_guard<std::mutex> inner(get_std_mutex());
    // CHECK-MESSAGES: :[[@LINE+1]]:28: warning: do not acquire the GIL via 'pybind11::gil_scoped_acquire' while holding lock 'outer' [pybind-cast-in-lock]
    py::gil_scoped_acquire gil;
    // CHECK-MESSAGES: :[[@LINE-6]]:31: note: lock 'outer' acquired here
    (void)release;
    (void)gil;
  }
}

void test_multi_declarator_locks(int x) {
  std::unique_lock<std::mutex> l1(get_std_mutex()), l2(get_std_mutex());
  l1.unlock();
  // CHECK-MESSAGES: :[[@LINE+1]]:3: warning: do not call 'pybind11::cast' while holding lock 'l2'; release the lock before converting Python objects to avoid deadlocks with the Python garbage collector [pybind-cast-in-lock]
  py::cast(x);
  // CHECK-MESSAGES: :[[@LINE-4]]:53: note: lock 'l2' acquired here
}

void test_if_condition_var_lock(int x) {
  if (auto lock = std::unique_lock<std::mutex>(get_std_mutex(), std::try_to_lock)) {
    // CHECK-MESSAGES: :[[@LINE+1]]:5: warning: do not call 'pybind11::cast' while holding lock 'lock'; release the lock before converting Python objects to avoid deadlocks with the Python garbage collector [pybind-cast-in-lock]
    py::cast(x);
    // CHECK-MESSAGES: :[[@LINE-3]]:12: note: lock 'lock' acquired here
  } else {
    py::cast(x);
  }
}

void test_switch_case_labeled_unlock(int x) {
  std::unique_lock<std::mutex> lock(get_std_mutex());
  switch (x) {
  case 1:
    lock.unlock();
    py::cast(x);
    break;
  default:
    break;
  }
}
