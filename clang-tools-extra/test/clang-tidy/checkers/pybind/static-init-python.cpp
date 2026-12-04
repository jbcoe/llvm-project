// RUN: %check_clang_tidy %s pybind-static-init-python %t

namespace std {
template <typename K, typename V>
class map {};
} // namespace std

namespace absl {
template <typename T>
class NoDestructor {
public:
  template <typename... Args>
  explicit NoDestructor(Args &&...);
  T &operator*();
};
} // namespace absl

namespace pybind11 {
class handle {};
class object : public handle {
public:
  object() = default;
  object(object &&) = default;
};
class dict : public object {};
class str : public object {
public:
  explicit str(const char *);
};
class function : public object {};
class module_ : public object {
public:
  static module_ import(const char *name);
};
struct gil_scoped_acquire {};

template <typename T>
class gil_safe_call_once_and_store {
public:
  template <typename Fn>
  gil_safe_call_once_and_store &call_once_and_store_result(Fn &&) {
    return *this;
  }
  T &get_stored();
};
} // namespace pybind11

namespace nanobind {
class handle {};
class object : public handle {};
class module_ : public object {
public:
  static module_ import_(const char *name);
};
} // namespace nanobind

struct PyObject {};
extern "C" PyObject *PyImport_ImportModule(const char *name);
extern "C" PyObject *PyDict_New();
extern "C" void *PyCapsule_Import(const char *name, int no_block);
extern "C" PyObject *PyLong_FromLong(long v);
extern "C" PyObject *PyBytes_FromString(const char *v);
extern "C" PyObject *Py_BuildValue(const char *fmt, ...);
extern "C" PyObject *PyEval_GetBuiltins();
extern "C" int PyGILState_Check();

namespace py = pybind11;

// Bad: global owning py::object destroyed after Py_Finalize().
static py::object g_global_obj;
// CHECK-MESSAGES: :[[@LINE-1]]:19: warning: static variable 'g_global_obj' owns a Python object whose destructor runs after 'Py_Finalize()' [pybind-static-init-python]

// Bad: global container of py::function destroyed after Py_Finalize().
static std::map<int, py::function> g_callbacks;
// CHECK-MESSAGES: :[[@LINE-1]]:36: warning: static variable 'g_callbacks' owns a Python object whose destructor runs after 'Py_Finalize()' [pybind-static-init-python]

const py::module_ &get_numpy_bad() {
  // Bad: function-local static calling py::module_::import (deadlocks __cxa_guard vs GIL).
  static absl::NoDestructor<py::module_> np(py::module_::import("numpy"));
  // CHECK-MESSAGES: :[[@LINE-1]]:42: warning: function-local static 'np' invokes Python during initialization; use 'gil_safe_call_once_and_store' [pybind-static-init-python]
  return *np;
}

const py::module_ &get_numpy_good() {
  static py::gil_safe_call_once_and_store<py::module_> np;
  return np.call_once_and_store_result([] { return py::module_::import("numpy"); })
      .get_stored();
}

// Valid: eager init inside PYBIND11_MODULE init function with NoDestructor.
void pybind11_init_my_mod(py::module_ &m) {
  static absl::NoDestructor<py::module_> np(py::module_::import("numpy"));
  (void)np;
}

// Valid: static reference does not own a Python object.
const py::module_ &get_numpy_ref() {
  static const py::module_ &ref = get_numpy_good();
  return ref;
}

// Valid: static lambda storing (not invoking) a Python call.
void test_static_lambda() {
  static auto cb = [] { return py::module_::import("numpy"); };
  (void)cb;
}

// Bad: immediately invoked lambda (IIFE) invoking Python during static init.
void test_static_iife() {
  static const int kVal = [] {
    // CHECK-MESSAGES: :[[@LINE-1]]:20: warning: function-local static 'kVal' invokes Python during initialization; use 'gil_safe_call_once_and_store' [pybind-static-init-python]
    (void)py::module_::import("numpy");
    return 42;
  }();
  (void)kVal;
}

// Bad: namespace-scope static invoking Python during dynamic initialization.
static absl::NoDestructor<py::module_> g_eager_np(py::module_::import("numpy"));
// CHECK-MESSAGES: :[[@LINE-1]]:40: warning: static variable 'g_eager_np' invokes Python during initialization [pybind-static-init-python]

// Regression tests: non-owning template wrappers parameterized on py::object
// (such as MLIR's SafeInit<nanobind::object> or factory tags) must NOT warn.
template <typename T>
struct SafeInitWrapper {
  using Fn = T *(*)();
  explicit SafeInitWrapper(Fn f) : init_fn(f) {}
  T *ptr = nullptr;
  Fn init_fn;
};

template <typename Tag, typename PyType>
struct WrapperFactoryTag {};

void safe_template_wrappers() {
  static SafeInitWrapper<py::object> safe_init([]() -> py::object * {
    return new py::object(py::module_::import("builtins"));
  });
  (void)safe_init;
  static WrapperFactoryTag<int, py::object> tag;
  (void)tag;
}

// Regression test: user-defined py::object subclass whose 0-arg constructor
// does not allocate (like JAX's nb_class_ptr<T>) must NOT warn on `*new Sub()`.
struct UserObjPtr : py::object {
  UserObjPtr() = default;
};
static UserObjPtr &g_user_ptr = *new UserObjPtr();

// Regression test: user-defined class with custom destructor (e.g. deferred
// cleanup via a garbage manager) must NOT warn.
struct DeferredPyHolder {
  py::object obj;
  ~DeferredPyHolder() {}
};
void safe_custom_dtor() {
  thread_local DeferredPyHolder holder;
  (void)holder;
}

// Bad: thread_local owning py::object destroyed at thread exit.
void test_thread_local_owning() {
  thread_local py::object tl_obj;
  // CHECK-MESSAGES: :[[@LINE-1]]:27: warning: thread-local variable 'tl_obj' owns a Python object whose destructor may run without the GIL or after 'Py_Finalize()' [pybind-static-init-python]
  (void)tl_obj;
}

// Good: function-local thread_local with NoDestructor has no __cxa_guard and
// initializes lazily on first call in that thread.
void test_thread_local_init_ok() {
  thread_local absl::NoDestructor<py::module_> tl_mod(
      py::module_::import("numpy"));
  (void)tl_mod;
}

// Bad: namespace-scope thread_local invoking Python eagerly.
thread_local absl::NoDestructor<py::module_> g_tl_mod(
    py::module_::import("numpy"));
// CHECK-MESSAGES: :[[@LINE-2]]:46: warning: thread-local variable 'g_tl_mod' invokes Python during initialization [pybind-static-init-python]

// Bad: nanobind owning static variable.
static nanobind::object g_nb_obj;
// CHECK-MESSAGES: :[[@LINE-1]]:25: warning: static variable 'g_nb_obj' owns a Python object whose destructor runs after 'Py_Finalize()' [pybind-static-init-python]

// Good: PyGILState_Check() is a read-only query, not a Python call.
void test_gil_state_check_ok() {
  static int had_gil = PyGILState_Check();
  (void)had_gil;
}

// Good: moving a py::object is pointer-only; constexpr and PyInit_ are exempt.
void test_move_and_exemptions_ok(py::object o) {
  static absl::NoDestructor<py::object> moved(static_cast<py::object &&>(o));
  constexpr int kConst = 42;
  (void)moved;
  (void)kConst;
}

void PyInit_my_ext() {
  static absl::NoDestructor<py::module_> mod(py::module_::import("numpy"));
  (void)mod;
}

// Bad: NoDestructor<py::dict> default-constructs allocating dict, and
// NoDestructor<py::str> forwards a C-string to py::str's allocating ctor.
void test_nodestructor_allocating_ctors() {
  static absl::NoDestructor<py::dict> d_default;
  // CHECK-MESSAGES: :[[@LINE-1]]:39: warning: function-local static 'd_default' invokes Python during initialization; use 'gil_safe_call_once_and_store' [pybind-static-init-python]
  static absl::NoDestructor<py::str> s_lit("hello");
  // CHECK-MESSAGES: :[[@LINE-1]]:38: warning: function-local static 's_lit' invokes Python during initialization; use 'gil_safe_call_once_and_store' [pybind-static-init-python]
  (void)d_default;
  (void)s_lit;
}

// Bad: nanobind function-local static (does not suggest pybind11-only
// gil_safe_call_once_and_store).
void test_nanobind_static_init() {
  static absl::NoDestructor<nanobind::module_> nb_mod(
      nanobind::module_::import_("numpy"));
  // CHECK-MESSAGES: :[[@LINE-2]]:48: warning: static variable 'nb_mod' invokes Python during initialization [pybind-static-init-python]
  (void)nb_mod;
}

// Bad: CPython C-API calls in function-local static initializers (does not
// assume pybind11 is in use).
void test_c_api_static_init() {
  static PyObject *mod = PyImport_ImportModule("os");
  // CHECK-MESSAGES: :[[@LINE-1]]:20: warning: static variable 'mod' invokes Python during initialization [pybind-static-init-python]
  static PyObject *empty = PyDict_New();
  // CHECK-MESSAGES: :[[@LINE-1]]:20: warning: static variable 'empty' invokes Python during initialization [pybind-static-init-python]
  static void *cap = PyCapsule_Import("pkg._api", 0);
  // CHECK-MESSAGES: :[[@LINE-1]]:16: warning: static variable 'cap' invokes Python during initialization [pybind-static-init-python]
  static PyObject *num = PyLong_FromLong(42);
  // CHECK-MESSAGES: :[[@LINE-1]]:20: warning: static variable 'num' invokes Python during initialization [pybind-static-init-python]
  static PyObject *raw = PyBytes_FromString("abc");
  // CHECK-MESSAGES: :[[@LINE-1]]:20: warning: static variable 'raw' invokes Python during initialization [pybind-static-init-python]
  static PyObject *tup = Py_BuildValue("(i)", 1);
  // CHECK-MESSAGES: :[[@LINE-1]]:20: warning: static variable 'tup' invokes Python during initialization [pybind-static-init-python]
  static PyObject *builtins = PyEval_GetBuiltins();
  // CHECK-MESSAGES: :[[@LINE-1]]:20: warning: static variable 'builtins' invokes Python during initialization [pybind-static-init-python]
  (void)mod;
  (void)empty;
  (void)cap;
  (void)num;
  (void)raw;
  (void)tup;
  (void)builtins;
}

// Bad: gil_scoped_acquire inside a function-local static IIFE.
void test_gil_acquire_static_init() {
  static int initialized = [] {
    // CHECK-MESSAGES: :[[@LINE-1]]:14: warning: function-local static 'initialized' invokes Python during initialization; use 'gil_safe_call_once_and_store' [pybind-static-init-python]
    py::gil_scoped_acquire gil;
    (void)gil;
    return 1;
  }();
  (void)initialized;
}

// Bad: built-in allocating 0-arg subtype (py::dict()) in static initializer.
void test_allocating_subtype_static_init() {
  static absl::NoDestructor<py::dict> d{py::dict()};
  // CHECK-MESSAGES: :[[@LINE-1]]:39: warning: function-local static 'd' invokes Python during initialization; use 'gil_safe_call_once_and_store' [pybind-static-init-python]
  (void)d;
}

// Bad: lambda capture-initializer executes eagerly during static init.
void test_lambda_capture_init() {
  static auto cb = [m = py::module_::import("numpy")] { (void)m; };
  // CHECK-MESSAGES: :[[@LINE-1]]:15: warning: static variable 'cb' owns a Python object whose destructor runs after 'Py_Finalize()' [pybind-static-init-python]
  static auto cb2 = [p = PyImport_ImportModule("numpy")] { (void)p; };
  // CHECK-MESSAGES: :[[@LINE-1]]:15: warning: static variable 'cb2' invokes Python during initialization [pybind-static-init-python]
  (void)cb;
  (void)cb2;
}
