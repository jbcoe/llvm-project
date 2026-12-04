//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "PybindUtils.h"
#include "clang/AST/DeclTemplate.h"
#include "llvm/ADT/STLExtras.h"

namespace clang::tidy::pybind {

std::string getNormalizedQualifiedName(const CXXRecordDecl *RD) {
  if (!RD || !RD->getIdentifier())
    return "";
  // Strip inline and anonymous namespaces (e.g., std::__1::vector ->
  // std::vector).
  SmallVector<StringRef, 4> Parts;
  Parts.push_back(RD->getName());
  for (const DeclContext *DC = RD->getDeclContext(); DC; DC = DC->getParent()) {
    if (const auto *ND = dyn_cast<NamespaceDecl>(DC)) {
      if (!ND->isInline() && !ND->isAnonymousNamespace() && ND->getIdentifier())
        Parts.push_back(ND->getName());
    } else if (const auto *ParentRD = dyn_cast<CXXRecordDecl>(DC)) {
      if (!ParentRD->getIdentifier())
        return "";
      Parts.push_back(ParentRD->getName());
    }
  }
  std::string Result;
  for (auto It = Parts.rbegin(); It != Parts.rend(); ++It) {
    if (!Result.empty())
      Result += "::";
    Result += *It;
  }
  return Result;
}

static bool isInTopLevelNamespace(const Decl *D, StringRef NSName) {
  if (!D)
    return false;
  for (const DeclContext *DC = D->getDeclContext(); DC; DC = DC->getParent())
    if (const auto *ND = dyn_cast<NamespaceDecl>(DC);
        ND && ND->getName() == NSName && ND->getParent() &&
        ND->getParent()->getRedeclContext()->isTranslationUnit())
      return true;
  return false;
}

static bool isDirectGilScopedRelease(QualType QT) {
  if (QT.isNull() || QT->isReferenceType())
    return false;
  const CXXRecordDecl *RD = QT.getCanonicalType()->getAsCXXRecordDecl();
  return RD && RD->getName() == "gil_scoped_release" &&
         isInPybindOrNanobindNamespace(RD);
}

static bool isGilScopedReleaseImpl(QualType QT, unsigned Depth) {
  if (QT.isNull() || Depth > 4)
    return false;
  if (isDirectGilScopedRelease(QT))
    return true;
  if (QT->isReferenceType())
    return false;
  const CXXRecordDecl *RD = QT.getCanonicalType()->getAsCXXRecordDecl();
  if (!RD || !RD->hasDefinition())
    return false;
  if (isOrDerivesFromPybindType(RD, "gil_scoped_release"))
    return true;
  return llvm::any_of(RD->fields(), [Depth](const FieldDecl *FD) {
    return isGilScopedReleaseImpl(FD->getType(), Depth + 1);
  });
}

bool isInPybind11Namespace(const Decl *D) {
  return isInTopLevelNamespace(D, "pybind11");
}

bool isInNanobindNamespace(const Decl *D) {
  return isInTopLevelNamespace(D, "nanobind");
}

bool isInPybindOrNanobindNamespace(const Decl *D) {
  return isInPybind11Namespace(D) || isInNanobindNamespace(D);
}

bool isOrDerivesFromPybindType(const CXXRecordDecl *RD, StringRef BaseName) {
  if (!RD)
    return false;
  if (RD->getName() == BaseName && isInPybindOrNanobindNamespace(RD))
    return true;
  if (!RD->hasDefinition())
    return false;
  return llvm::any_of(RD->bases(), [BaseName](const CXXBaseSpecifier &Base) {
    const CXXRecordDecl *BaseRD =
        Base.getType().getCanonicalType()->getAsCXXRecordDecl();
    return BaseRD && isOrDerivesFromPybindType(BaseRD, BaseName);
  });
}

bool isOwningPyObject(QualType QT) {
  if (QT.isNull())
    return false;
  const CXXRecordDecl *RD =
      QT.getNonReferenceType().getCanonicalType()->getAsCXXRecordDecl();
  return isOrDerivesFromPybindType(RD, "object");
}

bool isAllocatingOwningPyObject(QualType QT) {
  if (QT.isNull() || !isOwningPyObject(QT))
    return false;
  const CXXRecordDecl *RD =
      QT.getNonReferenceType().getCanonicalType()->getAsCXXRecordDecl();
  if (!RD || !isInPybindOrNanobindNamespace(RD))
    return false;
  // Built-in pybind11/nanobind owning subtypes whose 0-arg constructors
  // allocate a Python object and require the GIL. Exact `object` and user
  // subclasses (e.g. `nb_class_ptr<T>`) are null-initialized.
  const StringRef Name = RD->getName();
  return Name == "dict" || Name == "list" || Name == "str" || Name == "bytes" ||
         Name == "set" || Name == "tuple" || Name == "bytearray" ||
         Name == "slice" || Name == "int_" || Name == "float_" ||
         Name == "bool_";
}

static bool isKnownOwningContainerTemplate(StringRef QName) {
  return QName == "std::vector" || QName == "std::list" ||
         QName == "std::deque" || QName == "std::set" ||
         QName == "std::multiset" || QName == "std::map" ||
         QName == "std::multimap" || QName == "std::unordered_set" ||
         QName == "std::unordered_map" || QName == "std::optional" ||
         QName == "std::variant" || QName == "std::pair" ||
         QName == "std::tuple" || QName == "std::array" ||
         QName == "std::unique_ptr" || QName == "std::shared_ptr" ||
         QName == "absl::flat_hash_map" || QName == "absl::flat_hash_set" ||
         QName == "absl::node_hash_map" || QName == "absl::node_hash_set" ||
         QName == "absl::btree_map" || QName == "absl::btree_set" ||
         QName == "absl::InlinedVector" || QName == "absl::StatusOr" ||
         QName == "llvm::SmallVector" || QName == "llvm::DenseMap" ||
         QName == "llvm::DenseSet" || QName == "llvm::StringMap";
}

static bool containsOwningPyObjectImpl(QualType QT, unsigned Depth) {
  if (QT.isNull() || Depth > 4 || QT->isReferenceType())
    return false;
  const QualType Canon = QT.getCanonicalType();
  if (const auto *AT = Canon->getAsArrayTypeUnsafe())
    return containsOwningPyObjectImpl(AT->getElementType(), Depth + 1);
  if (isOwningPyObject(Canon))
    return true;
  const CXXRecordDecl *RD = Canon->getAsCXXRecordDecl();
  if (!RD)
    return false;
  const StringRef Name = RD->getName();
  // NoDestructor and gil_safe_call_once_and_store intentionally suppress
  // destruction at process exit.
  if (Name == "NoDestructor" || Name == "gil_safe_call_once_and_store")
    return false;

  if (const auto *CTSD = dyn_cast<ClassTemplateSpecializationDecl>(RD)) {
    const std::string QName = getNormalizedQualifiedName(CTSD);
    if (isKnownOwningContainerTemplate(QName)) {
      const TemplateArgumentList &Args = CTSD->getTemplateArgs();
      for (unsigned I = 0; I < Args.size(); ++I) {
        const TemplateArgument &Arg = Args[I];
        if (Arg.getKind() == TemplateArgument::Type &&
            containsOwningPyObjectImpl(Arg.getAsType(), Depth + 1))
          return true;
        if (Arg.getKind() == TemplateArgument::Pack) {
          for (const TemplateArgument &PackArg : Arg.pack_elements())
            if (PackArg.getKind() == TemplateArgument::Type &&
                containsOwningPyObjectImpl(PackArg.getAsType(), Depth + 1))
              return true;
        }
      }
      return false;
    }
    // Do not blindly recurse into arbitrary std/absl/pybind templates such as
    // std::hash<py::object>, std::function<void(py::object)>, or
    // absl::AnyInvocable<void(py::object)>.
    if (isInTopLevelNamespace(RD, "std") || isInTopLevelNamespace(RD, "absl") ||
        isInPybindOrNanobindNamespace(RD))
      return false;
  }

  if (!RD->hasDefinition())
    return false;
  // A user-defined class with a non-defaulted custom destructor may safely
  // guard destruction (e.g. checking Py_IsInitialized() or deferring cleanup
  // via a garbage manager).
  if (const CXXDestructorDecl *Dtor = RD->getDestructor();
      Dtor && Dtor->isUserProvided())
    return false;
  for (const CXXBaseSpecifier &Base : RD->bases())
    if (containsOwningPyObjectImpl(Base.getType(), Depth + 1))
      return true;
  for (const FieldDecl *FD : RD->fields())
    if (containsOwningPyObjectImpl(FD->getType(), Depth + 1))
      return true;
  return false;
}

bool containsOwningPyObject(QualType QT) {
  return containsOwningPyObjectImpl(QT, /*Depth=*/0);
}

bool isGilScopedRelease(QualType QT) {
  return isGilScopedReleaseImpl(QT, /*Depth=*/0);
}

bool isGilScopedAcquire(QualType QT) {
  if (QT.isNull())
    return false;
  const CXXRecordDecl *RD =
      QT.getNonReferenceType().getCanonicalType()->getAsCXXRecordDecl();
  return RD && RD->getName() == "gil_scoped_acquire" &&
         isInPybindOrNanobindNamespace(RD);
}

bool isCallGuardWithGilScopedRelease(const Expr *E) {
  if (!E)
    return false;
  E = E->IgnoreParenImpCasts();

  const QualType QT = E->getType();
  if (QT.isNull())
    return false;

  const CXXRecordDecl *RD = QT.getCanonicalType()->getAsCXXRecordDecl();
  if (!RD || RD->getName() != "call_guard" ||
      !isInPybindOrNanobindNamespace(RD))
    return false;

  if (const auto *CTSD = dyn_cast<ClassTemplateSpecializationDecl>(RD)) {
    const TemplateArgumentList &Args = CTSD->getTemplateArgs();
    for (unsigned I = 0; I < Args.size(); ++I) {
      const TemplateArgument &Arg = Args[I];
      if (Arg.getKind() == TemplateArgument::Type &&
          isGilScopedRelease(Arg.getAsType()))
        return true;
      if (Arg.getKind() == TemplateArgument::Pack) {
        for (const auto &PackArg : Arg.pack_elements())
          if (PackArg.getKind() == TemplateArgument::Type &&
              isGilScopedRelease(PackArg.getAsType()))
            return true;
      }
    }
  }
  return false;
}

bool isNanobindNew(const Expr *E) {
  if (!E)
    return false;
  E = E->IgnoreImplicit()->IgnoreParens()->IgnoreImplicit();
  if (const auto *CE = dyn_cast<CallExpr>(E)) {
    if (const FunctionDecl *FD = CE->getDirectCallee();
        FD && FD->getIdentifier() && FD->getName() == "new_" &&
        isInNanobindNamespace(FD))
      return true;
  }
  const QualType QT = E->getType();
  if (!QT.isNull()) {
    if (const CXXRecordDecl *RD = QT.getCanonicalType()->getAsCXXRecordDecl();
        RD && RD->getName() == "new_" && isInNanobindNamespace(RD))
      return true;
  }
  return false;
}

bool isPybindInit(const Expr *E) {
  if (!E)
    return false;
  if (isNanobindNew(E))
    return true;
  E = E->IgnoreImplicit()->IgnoreParens()->IgnoreImplicit();

  if (const auto *CE = dyn_cast<CallExpr>(E)) {
    if (const FunctionDecl *FD = CE->getDirectCallee();
        FD && FD->getIdentifier()) {
      const StringRef Name = FD->getName();
      if ((Name == "init" || Name == "init_alias") &&
          isInPybindOrNanobindNamespace(FD))
        return true;
    }
  }

  const QualType QT = E->getType();
  if (!QT.isNull()) {
    if (const CXXRecordDecl *RD = QT.getCanonicalType()->getAsCXXRecordDecl()) {
      const StringRef Name = RD->getName();
      if ((Name == "init" || Name == "constructor" ||
           Name == "alias_constructor" || Name == "factory" ||
           Name == "init_factory" || Name == "init_implicit" ||
           Name == "pickle_factory") &&
          isInPybindOrNanobindNamespace(RD))
        return true;
    }
  }
  return false;
}

} // namespace clang::tidy::pybind
