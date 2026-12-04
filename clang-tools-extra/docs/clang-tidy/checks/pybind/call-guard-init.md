```{title} clang-tidy - pybind-call-guard-init
```

# pybind-call-guard-init

Finds instances where `py::call_guard<py::gil_scoped_release>()` (or a custom
RAII wrapper holding a `gil_scoped_release` member) is passed to
`py::class_::def(...)` alongside `py::init(...)` (or `nanobind::call_guard` on
`nanobind::init<...>()`) in cases that execute Python or pybind11 internals
without holding the GIL:

- `py::init(factory)` returning a holder (`std::unique_ptr`, `std::shared_ptr`,
  `pybind11::memory::smart_holder`, or a custom holder specified in
  `py::class_<T, Holder>`), where `pybind11::detail::initimpl::construct()`
  calls `init_instance()` and mutates the global `registered_instances` map
  without holding the GIL;
- `py::init` / `nanobind::init` accepting Python-object parameters
  (`py::object`, `py::handle`, etc.);
- `py::init` / `py::init_alias` / `nanobind::init` on a class with a trampoline
  alias subclass.

Plain non-alias `py::init<PureCppArgs...>()` and `nanobind::init<PureCppArgs...>()`
constructors are not flagged because instance registration runs after the
`call_guard` re-acquires the GIL.

For single-guard holder-returning factory lambdas that do not touch Python APIs,
this check emits a FixIt that moves the GIL release inside the lambda body:

```cpp
// Incorrect:
cl.def(py::init([](int arg) {
         return std::make_unique<MyClass>(arg);
       }),
       py::call_guard<py::gil_scoped_release>());

// Correct:
cl.def(py::init([](int arg) {
         py::gil_scoped_release release;
         return std::make_unique<MyClass>(arg);
       }));
```
