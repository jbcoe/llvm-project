// RUN: %check_clang_tidy %s pybind-cast-in-lock %t -- \
// RUN:   -config='{CheckOptions: {pybind-cast-in-lock.LockGuards: "MyCustomLock"}}'

namespace std {
class mutex {};
template <typename T>
class lock_guard {
public:
  explicit lock_guard(T &);
  ~lock_guard();
};
} // namespace std

namespace pybind11 {
class object {};
template <typename T>
object cast(const T &);
} // namespace pybind11

namespace py = pybind11;

struct MyCustomLock {
  explicit MyCustomLock(std::mutex &);
  ~MyCustomLock();
};

std::mutex &get_mutex();

void test_custom_lock_guard_option(int x) {
  MyCustomLock my_lock(get_mutex());
  // CHECK-MESSAGES: :[[@LINE+1]]:3: warning: do not call 'pybind11::cast' while holding lock 'my_lock'; release the lock before converting Python objects to avoid deadlocks with the Python garbage collector [pybind-cast-in-lock]
  py::cast(x);
  // CHECK-MESSAGES: :[[@LINE-3]]:16: note: lock 'my_lock' acquired here
}

void test_default_guard_ignored_when_overridden(int x) {
  std::lock_guard<std::mutex> lock(get_mutex());
  py::cast(x);
}
