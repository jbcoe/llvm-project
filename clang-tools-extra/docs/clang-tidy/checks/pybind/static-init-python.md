```{title} clang-tidy - pybind-static-init-python
```

# pybind-static-init-python

Finds static- and thread-storage-duration variables that either:

1. Invoke Python (`py::module_::import`, `nb::module_::import_`, `PyImport_*`,
   `PyCapsule_Import`, `py::cast`, `gil_scoped_acquire`, etc.) inside a
   `static` or namespace-scope `thread_local` initializer (excluding module
   initialization functions such as `pybind11_init_*`, `PyInit_*`, and
   `nanobind_init_*`).
2. Own a `pybind11::object` / `nanobind::object` (or container thereof) without
   `NoDestructor`, `gil_safe_call_once_and_store`, or a user-provided
   destructor, causing its destructor to run after `Py_Finalize()` (or at
   thread exit without guaranteed GIL state for `thread_local` variables).

## Why function-local `static` initialization is unsafe with Python

C++11 guarantees thread-safe initialization of function-local `static` variables
by guarding the initializer with a hidden lock (`__cxa_guard_acquire` /
`__cxa_guard_release`). Combining this hidden lock with Python creates subtle
AB-BA deadlocks even when every caller holds the GIL:

- **GIL release during Python execution:** Thread 1 enters the function holding
  the GIL, acquires `__cxa_guard`, and calls into Python (e.g.,
  `py::module_::import`, `PyCapsule_Import`, or `py::cast`). Python's import
  machinery, file I/O, or bytecode evaluation can release the GIL. Thread 2
  then acquires the GIL, enters the same function, and blocks on `__cxa_guard`
  while holding the GIL; Thread 1 then blocks trying to re-acquire the GIL.
- **Direct lock-order inversion:** If the `static` initializer acquires the GIL
  (e.g., `gil_scoped_acquire`) while another thread already holds the GIL and
  enters the same function, Thread 1 holds `__cxa_guard` waiting for the GIL
  while Thread 2 holds the GIL waiting for `__cxa_guard`.
- **Python 3.13+ free-threading:** Holding `__cxa_guard` across Python calls
  can deadlock with Python's stop-the-world GC pauses if another thread blocks
  on `__cxa_guard` while attached to the runtime.

## How to fix

For `pybind11` (>= 2.13), use `PYBIND11_CONSTINIT static
py::gil_safe_call_once_and_store<T>`, which avoids holding a C++ guard across
Python execution and safely leaks or cleans up the cached object:

```cpp
// Incorrect:
const py::module_ &get_numpy() {
  static absl::NoDestructor<py::module_> np(py::module_::import("numpy"));
  return *np;
}

// Correct (pybind11):
const py::module_ &get_numpy() {
  PYBIND11_CONSTINIT static py::gil_safe_call_once_and_store<py::module_> np;
  return np.call_once_and_store_result([] {
             return py::module_::import("numpy");
           })
      .get_stored();
}
```

For `nanobind` (or raw `PyObject*` / C API pointers such as `PyProto_API*`),
use constant-initialized `std::atomic` variables (which have no `__cxa_guard`)
or a lock-ordered helper that releases the GIL before acquiring any C++ mutex.
