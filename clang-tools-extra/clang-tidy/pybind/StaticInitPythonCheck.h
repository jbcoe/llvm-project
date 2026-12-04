//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_TOOLS_EXTRA_CLANG_TIDY_PYBIND_STATICINITPYTHONCHECK_H
#define LLVM_CLANG_TOOLS_EXTRA_CLANG_TIDY_PYBIND_STATICINITPYTHONCHECK_H

#include "../ClangTidyCheck.h"

namespace clang::tidy::pybind {

/// Finds static- and thread-storage-duration variables that either:
/// 1. Run Python/pybind11/nanobind calls inside a `static` or namespace-scope
///    `thread_local` initializer (risking `__cxa_guard` / GIL lock-order
///    deadlocks or running before `Py_Initialize()`), excluding module
///    initialization functions (`pybind11_init_*`, `PyInit_*`,
///    `nanobind_init_*`), or
/// 2. Own a `pybind11::object` / `nanobind::object` (or container thereof)
///    whose destructor runs after `Py_Finalize()` or at thread exit without
///    the GIL.
///
/// For the user-facing documentation see:
/// https://clang.llvm.org/extra/clang-tidy/checks/pybind/static-init-python.html
class StaticInitPythonCheck : public ClangTidyCheck {
public:
  StaticInitPythonCheck(StringRef Name, ClangTidyContext *Context)
      : ClangTidyCheck(Name, Context) {}
  bool isLanguageVersionSupported(const LangOptions &LangOpts) const override {
    return LangOpts.CPlusPlus;
  }
  void registerMatchers(ast_matchers::MatchFinder *Finder) override;
  void check(const ast_matchers::MatchFinder::MatchResult &Result) override;
};

} // namespace clang::tidy::pybind

#endif // LLVM_CLANG_TOOLS_EXTRA_CLANG_TIDY_PYBIND_STATICINITPYTHONCHECK_H
