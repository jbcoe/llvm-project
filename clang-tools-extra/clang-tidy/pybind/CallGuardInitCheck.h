//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_TOOLS_EXTRA_CLANG_TIDY_PYBIND_CALLGUARDINITCHECK_H
#define LLVM_CLANG_TOOLS_EXTRA_CLANG_TIDY_PYBIND_CALLGUARDINITCHECK_H

#include "../ClangTidyCheck.h"

namespace clang::tidy::pybind {

/// Finds `py::init` / `nb::init` definitions guarded by
/// `call_guard<gil_scoped_release>` that execute Python/pybind11 internals
/// without holding the GIL:
/// - `py::init(factory)` returning a holder (`std::unique_ptr`,
///   `std::shared_ptr`, etc.), where `init_instance` mutates the global
///   `registered_instances` map without the GIL;
/// - `py::init` / `nb::init` taking Python-object arguments (`py::object`,
///   `py::handle`, etc.);
/// - `py::init` / `py::init_alias` / `nb::init` on a class with a trampoline
///   alias.
///
/// For the user-facing documentation see:
/// http://clang.llvm.org/extra/clang-tidy/checks/pybind/call-guard-init.html
class CallGuardInitCheck : public ClangTidyCheck {
public:
  CallGuardInitCheck(StringRef Name, ClangTidyContext *Context)
      : ClangTidyCheck(Name, Context) {}
  void registerMatchers(ast_matchers::MatchFinder *Finder) override;
  void check(const ast_matchers::MatchFinder::MatchResult &Result) override;
  bool isLanguageVersionSupported(const LangOptions &LangOpts) const override {
    return LangOpts.CPlusPlus;
  }
};

} // namespace clang::tidy::pybind

#endif // LLVM_CLANG_TOOLS_EXTRA_CLANG_TIDY_PYBIND_CALLGUARDINITCHECK_H
