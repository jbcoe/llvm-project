// RUN: %check_clang_tidy -std=c++14-or-later %s pybind-call-guard-init %t -- -- -isystem %clang_tidy_headers/std

#include <memory>
#include <vector>

namespace pybind11 {

namespace memory {
struct smart_holder {};
} // namespace memory

namespace detail {
template <typename... Args>
struct constructor {};

template <typename Func>
struct factory {};
} // namespace detail

struct handle {};
struct object : handle {};
struct list : object {};
struct dict : object {};

template <typename... Args>
detail::constructor<Args...> init() {
  return detail::constructor<Args...>();
}

template <typename... Args>
detail::constructor<Args...> init_alias() {
  return detail::constructor<Args...>();
}

template <typename Func>
detail::factory<Func> init(Func &&) {
  return detail::factory<Func>();
}

struct gil_scoped_release {};

template <typename... Ts>
struct call_guard {};

struct arg {
  arg(const char *) {}
};

template <typename Class, typename... Options>
struct class_ {
  template <typename... Args>
  class_ &def(Args &&...);
};

} // namespace pybind11

namespace py = pybind11;

struct CustomGuard {};

struct Foo {
  Foo();
  Foo(int, int);
  Foo(int);
  explicit Foo(py::list);
  virtual ~Foo();
  void bar();
};

struct FooTrampoline : Foo {};

struct CustomGilReleaseWrapper {
  py::gil_scoped_release release;
};

void helper_py_fn();
namespace pybind11 {
void py_api_call();
} // namespace pybind11

std::unique_ptr<Foo> make_foo_factory(int x);

#define DEF_GUARDED_FACTORY(CL)                                                \
  (CL).def(py::init([]() { return std::make_unique<Foo>(); }),                 \
           py::call_guard<py::gil_scoped_release>())

template <typename T>
struct CustomHolder {
  explicit CustomHolder(T *);
};

void register_custom_holder(py::class_<Foo, CustomHolder<Foo>> &holder_cl,
                            py::class_<Foo> &cl) {
  // Factory returning pybind11::memory::smart_holder warns.
  cl.def(py::init([]() { return py::memory::smart_holder{}; }),
         py::call_guard<py::gil_scoped_release>());
  // CHECK-MESSAGES: :[[@LINE-1]]:10: warning: do not use 'call_guard' with a GIL-releasing guard on 'init'; release the GIL inside the factory function body instead [pybind-call-guard-init]
  // CHECK-FIXES: cl.def(py::init([]() { py::gil_scoped_release release; return py::memory::smart_holder{}; }));

  // Factory returning custom holder specified in class_<T, CustomHolder<T>> warns.
  holder_cl.def(py::init([](int x) { return CustomHolder<Foo>(new Foo(x)); }),
                py::call_guard<py::gil_scoped_release>());
  // CHECK-MESSAGES: :[[@LINE-1]]:17: warning: do not use 'call_guard' with a GIL-releasing guard on 'init'; release the GIL inside the factory function body instead [pybind-call-guard-init]
  // CHECK-FIXES: holder_cl.def(py::init([](int x) { py::gil_scoped_release release; return CustomHolder<Foo>(new Foo(x)); }));

  // Lambda parameter named `release` warns without FixIt.
  cl.def(py::init([](int release) { return std::make_unique<Foo>(release); }),
         py::call_guard<py::gil_scoped_release>());
  // CHECK-MESSAGES: :[[@LINE-1]]:10: warning: do not use 'call_guard' with a GIL-releasing guard on 'init'; release the GIL inside the factory function body instead [pybind-call-guard-init]
  // CHECK-FIXES: cl.def(py::init([](int release) { return std::make_unique<Foo>(release); }),

  // Lambda init-capture named `release` warns without FixIt.
  cl.def(py::init([release = 1]() { return std::make_unique<Foo>(release); }),
         py::call_guard<py::gil_scoped_release>());
  // CHECK-MESSAGES: :[[@LINE-1]]:10: warning: do not use 'call_guard' with a GIL-releasing guard on 'init'; release the GIL inside the factory function body instead [pybind-call-guard-init]
  // CHECK-FIXES: cl.def(py::init([release = 1]() { return std::make_unique<Foo>(release); }),
}

void register_foo(py::class_<Foo> &cl,
                  py::class_<Foo, FooTrampoline> &alias_cl) {
  // Factory returning std::unique_ptr / std::shared_ptr: init_instance runs
  // without the GIL -> data race on registered_instances.
  cl.def(py::init([](int x) { return std::make_unique<Foo>(x); }),
         py::call_guard<py::gil_scoped_release>());
  // CHECK-MESSAGES: :[[@LINE-1]]:10: warning: do not use 'call_guard' with a GIL-releasing guard on 'init'; release the GIL inside the factory function body instead [pybind-call-guard-init]
  // CHECK-FIXES: cl.def(py::init([](int x) { py::gil_scoped_release release; return std::make_unique<Foo>(x); }));

  cl.def(py::init([](int x) { return std::make_shared<Foo>(x); }),
         py::call_guard<CustomGilReleaseWrapper>());
  // CHECK-MESSAGES: :[[@LINE-1]]:10: warning: do not use 'call_guard' with a GIL-releasing guard on 'init'; release the GIL inside the factory function body instead [pybind-call-guard-init]
  // CHECK-FIXES: cl.def(py::init([](int x) { CustomGilReleaseWrapper release; return std::make_shared<Foo>(x); }));

  // call_guard before init(factory).
  cl.def(py::call_guard<py::gil_scoped_release>(),
         py::init([]() { return std::make_unique<Foo>(); }));
  // CHECK-MESSAGES: :[[@LINE-2]]:10: warning: do not use 'call_guard' with a GIL-releasing guard on 'init'; release the GIL inside the factory function body instead [pybind-call-guard-init]
  // CHECK-FIXES: cl.def(py::init([]() { py::gil_scoped_release release; return std::make_unique<Foo>(); }));

  // Multi-guard call_guard warns without emitting a FixIt.
  cl.def(py::init([](int x) { return std::make_unique<Foo>(x); }),
         py::call_guard<CustomGuard, py::gil_scoped_release>());
  // CHECK-MESSAGES: :[[@LINE-1]]:10: warning: do not use 'call_guard' with a GIL-releasing guard on 'init'; release the GIL inside the factory function body instead [pybind-call-guard-init]
  // CHECK-FIXES: cl.def(py::init([](int x) { return std::make_unique<Foo>(x); }),

  // Free-function factory returning std::unique_ptr warns without FixIt.
  cl.def(py::init(&make_foo_factory), py::call_guard<py::gil_scoped_release>());
  // CHECK-MESSAGES: :[[@LINE-1]]:39: warning: do not use 'call_guard' with a GIL-releasing guard on 'init'; release the GIL inside the factory function body instead [pybind-call-guard-init]
  // CHECK-FIXES: cl.def(py::init(&make_foo_factory), py::call_guard<py::gil_scoped_release>());

  // Lambda declaring local `release` warns without FixIt.
  cl.def(py::init([](int x) { int release = x; return std::make_unique<Foo>(release); }),
         py::call_guard<py::gil_scoped_release>());
  // CHECK-MESSAGES: :[[@LINE-1]]:10: warning: do not use 'call_guard' with a GIL-releasing guard on 'init'; release the GIL inside the factory function body instead [pybind-call-guard-init]
  // CHECK-FIXES: cl.def(py::init([](int x) { int release = x; return std::make_unique<Foo>(release); }),

  // Lambda calling a pybind11 API warns without FixIt.
  cl.def(py::init([](int x) { py::py_api_call(); return std::make_unique<Foo>(x); }),
         py::call_guard<py::gil_scoped_release>());
  // CHECK-MESSAGES: :[[@LINE-1]]:10: warning: do not use 'call_guard' with a GIL-releasing guard on 'init'; release the GIL inside the factory function body instead [pybind-call-guard-init]
  // CHECK-FIXES: cl.def(py::init([](int x) { py::py_api_call(); return std::make_unique<Foo>(x); }),

  // Macro expansion warns without FixIt.
  DEF_GUARDED_FACTORY(cl);
  // CHECK-MESSAGES: :[[@LINE-1]]:3: warning: do not use 'call_guard' with a GIL-releasing guard on 'init'; release the GIL inside the factory function body instead [pybind-call-guard-init]
  // CHECK-FIXES: DEF_GUARDED_FACTORY(cl);

  // Python-object parameter in py::init<Args...>().
  cl.def(py::init<py::list>(), py::call_guard<py::gil_scoped_release>());
  // CHECK-MESSAGES: :[[@LINE-1]]:32: warning: do not use 'call_guard' with a GIL-releasing guard on 'init'; release the GIL inside the C++ constructor instead [pybind-call-guard-init]

  // Container of Python objects by const-ref in py::init<Args...>().
  cl.def(py::init<const std::vector<py::object> &>(),
         py::call_guard<py::gil_scoped_release>());
  // CHECK-MESSAGES: :[[@LINE-1]]:10: warning: do not use 'call_guard' with a GIL-releasing guard on 'init'; release the GIL inside the C++ constructor instead [pybind-call-guard-init]

  // Python-object parameter in factory lambda.
  cl.def(py::init([](py::list xs) { return new Foo(xs); }),
         py::call_guard<py::gil_scoped_release>());
  // CHECK-MESSAGES: :[[@LINE-1]]:10: warning: do not use 'call_guard' with a GIL-releasing guard on 'init'; release the GIL inside the factory function body instead [pybind-call-guard-init]

  // Trampoline/alias class with py::init<>() and explicit py::init_alias<>().
  alias_cl.def(py::init<>(), py::call_guard<py::gil_scoped_release>());
  // CHECK-MESSAGES: :[[@LINE-1]]:30: warning: do not use 'call_guard' with a GIL-releasing guard on 'init'; release the GIL inside the C++ constructor instead [pybind-call-guard-init]

  cl.def(py::init_alias<>(), py::call_guard<py::gil_scoped_release>());
  // CHECK-MESSAGES: :[[@LINE-1]]:30: warning: do not use 'call_guard' with a GIL-releasing guard on 'init'; release the GIL inside the C++ constructor instead [pybind-call-guard-init]

  // Safe usages must NOT warn:
  // Plain py::init<PureCppArgs...>() on a non-alias class runs init_instance
  // after call_guard re-acquires the GIL.
  cl.def(py::init<>(), py::call_guard<py::gil_scoped_release>());
  cl.def(py::init<int, int>(), py::arg("a"), py::arg("b"),
         py::call_guard<py::gil_scoped_release>());
  cl.def(py::init([](int x) { return new Foo(x); }),
         py::call_guard<py::gil_scoped_release>());
  cl.def("bar", &Foo::bar, py::call_guard<py::gil_scoped_release>());
  cl.def(py::init<>());
  cl.def(py::init<int>(), py::call_guard<CustomGuard>());
  cl.def(py::init([](int x) {
    py::gil_scoped_release nogil;
    return std::make_unique<Foo>(x);
  }));
}

namespace nanobind {
struct handle {};
struct object : handle {};
struct gil_scoped_release {};
template <typename... Ts>
struct call_guard {};
template <typename... Args>
struct init {};
template <typename Func>
struct new_ {
  explicit new_(Func &&) {}
};
template <typename Class, typename... Options>
struct class_ {
  template <typename... Args>
  class_ &def(Args &&...);
};
} // namespace nanobind

void register_nanobind(nanobind::class_<Foo> &nb_cl) {
  // Python-object parameter in nanobind::init warns.
  nb_cl.def(nanobind::init<nanobind::object>(),
            nanobind::call_guard<nanobind::gil_scoped_release>());
  // CHECK-MESSAGES: :[[@LINE-1]]:13: warning: do not use 'call_guard' with a GIL-releasing guard on 'init'; release the GIL inside the C++ constructor instead [pybind-call-guard-init]

  // Plain nanobind::init<>() on a non-alias class is safe and must NOT warn.
  nb_cl.def(nanobind::init<>(),
            nanobind::call_guard<nanobind::gil_scoped_release>());

  // nanobind::new_ guards only the factory call and must NOT warn.
  auto nb_factory = []() { return std::make_unique<Foo>(); };
  nb_cl.def(nanobind::new_<decltype(nb_factory)>(static_cast<decltype(nb_factory) &&>(nb_factory)),
            nanobind::call_guard<nanobind::gil_scoped_release>());
}

template <typename T>
py::call_guard<py::gil_scoped_release> make_guard();

struct InitFunctor {
  py::detail::constructor<> operator()() const { return {}; }
};

template <typename Guard>
void register_templated(py::class_<Foo> &cl) {
  // Template instantiation warns without emitting a FixIt.
  cl.def(py::init([]() { return std::make_unique<Foo>(); }),
         py::call_guard<Guard>());
  // CHECK-MESSAGES: :[[@LINE-1]]:10: warning: do not use 'call_guard' with a GIL-releasing guard on 'init'; release the GIL inside the factory function body instead [pybind-call-guard-init]
  // CHECK-FIXES: cl.def(py::init([]() { return std::make_unique<Foo>(); }),
}

void register_edge_cases(py::class_<Foo> &cl) {
  // Functor returning py::detail::constructor<> must not crash.
  InitFunctor make_init;
  cl.def(make_init(), py::call_guard<py::gil_scoped_release>());

  // Helper returning call_guard warns without FixIt (must not slice `<int>`).
  cl.def(py::init([]() { return std::make_unique<Foo>(); }),
         make_guard<int>());
  // CHECK-MESSAGES: :[[@LINE-1]]:10: warning: do not use 'call_guard' with a GIL-releasing guard on 'init'; release the GIL inside the factory function body instead [pybind-call-guard-init]
  // CHECK-FIXES: make_guard<int>());

  // Variable holding a factory lambda warns without FixIt.
  auto factory_var = [](int x) { return std::make_unique<Foo>(x); };
  cl.def(py::init(factory_var), py::call_guard<py::gil_scoped_release>());
  // CHECK-MESSAGES: :[[@LINE-1]]:33: warning: do not use 'call_guard' with a GIL-releasing guard on 'init'; release the GIL inside the factory function body instead [pybind-call-guard-init]

  // Lambda referencing outer `release` warns without FixIt.
  int release = 42;
  cl.def(py::init([&]() { return std::make_unique<Foo>(release); }),
         py::call_guard<py::gil_scoped_release>());
  // CHECK-MESSAGES: :[[@LINE-1]]:10: warning: do not use 'call_guard' with a GIL-releasing guard on 'init'; release the GIL inside the factory function body instead [pybind-call-guard-init]
  // CHECK-FIXES: cl.def(py::init([&]() { return std::make_unique<Foo>(release); }),

  // Lambda constructing a pybind11 object warns without FixIt.
  cl.def(py::init([]() { py::dict d; (void)d; return std::make_unique<Foo>(); }),
         py::call_guard<py::gil_scoped_release>());
  // CHECK-MESSAGES: :[[@LINE-1]]:10: warning: do not use 'call_guard' with a GIL-releasing guard on 'init'; release the GIL inside the factory function body instead [pybind-call-guard-init]
  // CHECK-FIXES: cl.def(py::init([]() { py::dict d; (void)d; return std::make_unique<Foo>(); }),

  register_templated<py::gil_scoped_release>(cl);
  register_templated<CustomGuard>(cl);
}
