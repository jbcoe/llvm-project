//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_TOOLS_EXTRA_CLANG_TIDY_PYBIND_PYBINDUTILS_H
#define LLVM_CLANG_TOOLS_EXTRA_CLANG_TIDY_PYBIND_PYBINDUTILS_H

#include "clang/AST/Decl.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/Expr.h"
#include "clang/AST/Type.h"
#include "llvm/ADT/StringRef.h"
#include <string>

namespace clang::tidy::pybind {

/// Returns the qualified name of \p RD with inline and anonymous namespaces
/// stripped (e.g. `std::__1::vector` -> `std::vector`).
std::string getNormalizedQualifiedName(const CXXRecordDecl *RD);

/// Returns true if \p D is declared inside the top-level `pybind11` namespace.
bool isInPybind11Namespace(const Decl *D);

/// Returns true if \p D is declared inside the top-level `nanobind` namespace.
bool isInNanobindNamespace(const Decl *D);

/// Returns true if \p D is declared inside top-level `pybind11` or `nanobind`.
bool isInPybindOrNanobindNamespace(const Decl *D);

/// Returns true if \p RD is or derives from a class named \p BaseName inside
/// top-level `pybind11` or `nanobind`.
bool isOrDerivesFromPybindType(const CXXRecordDecl *RD, StringRef BaseName);

/// Returns true if \p QT is or derives from `pybind11::object` or
/// `nanobind::object`.
bool isOwningPyObject(QualType QT);

/// Returns true if \p QT is an owning `object` subtype whose default (0-arg)
/// constructor allocates a Python object and requires the GIL (e.g., `dict`,
/// `list`, `str`, `bytes`, `set`, `tuple`), excluding exact `object`.
bool isAllocatingOwningPyObject(QualType QT);

/// Returns true if \p QT is or owns a `pybind11::object` or `nanobind::object`
/// (e.g., `std::vector<py::bytes>`, `std::map<K, py::object>`, or a struct
/// with an owning member). Returns false for reference types.
bool containsOwningPyObject(QualType QT);

/// Returns true if \p QT is `pybind11::gil_scoped_release`,
/// `nanobind::gil_scoped_release`, or a struct/class containing or deriving
/// from one.
bool isGilScopedRelease(QualType QT);

/// Returns true if \p QT is `pybind11::gil_scoped_acquire` or
/// `nanobind::gil_scoped_acquire`.
bool isGilScopedAcquire(QualType QT);

/// Returns true if \p E is a `call_guard<...>` expression containing a
/// GIL-releasing guard.
bool isCallGuardWithGilScopedRelease(const Expr *E);

/// Returns true if \p E is a `pybind11::init(...)`, `nanobind::init<...>()`,
/// or `nanobind::new_(...)` expression.
bool isPybindInit(const Expr *E);

/// Returns true if \p E is a `nanobind::new_(...)` expression.
bool isNanobindNew(const Expr *E);

} // namespace clang::tidy::pybind

#endif // LLVM_CLANG_TOOLS_EXTRA_CLANG_TIDY_PYBIND_PYBINDUTILS_H
