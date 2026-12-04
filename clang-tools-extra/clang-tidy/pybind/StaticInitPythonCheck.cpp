//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "StaticInitPythonCheck.h"

#include "PybindUtils.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/AST/Expr.h"
#include "clang/AST/ExprCXX.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/ASTMatchers/ASTMatchFinder.h"
#include "llvm/ADT/STLExtras.h"

using namespace clang::ast_matchers;

namespace clang::tidy::pybind {

namespace {

class PythonCallFinder : public RecursiveASTVisitor<PythonCallFinder> {
public:
  bool Found = false;
  bool IsPybind11 = false;

  // Do not descend into deferred callable bodies (lambdas / local classes)
  // that are merely stored rather than executed during static initialization,
  // but still inspect lambda capture initializers (which execute eagerly).
  bool TraverseLambdaExpr(LambdaExpr *LE) {
    return llvm::all_of(LE->capture_inits(), [this](Expr *CapInit) {
      return !CapInit || TraverseStmt(CapInit);
    });
  }
  bool TraverseCXXRecordDecl(CXXRecordDecl *) { return true; }

  bool VisitCXXOperatorCallExpr(CXXOperatorCallExpr *OCE) {
    // Handle immediately invoked lambdas (IIFEs), e.g., `static int x = []{
    // ... }();`.
    if (OCE->getOperator() == OO_Call && OCE->getNumArgs() >= 1) {
      const Expr *CalleeObj =
          OCE->getArg(0)->IgnoreImplicit()->IgnoreParens()->IgnoreImplicit();
      if (const auto *LE = dyn_cast<LambdaExpr>(CalleeObj);
          LE && LE->getBody() && !TraverseStmt(LE->getBody()))
        return false;
    }
    if (OCE->getOperator() == OO_Call || OCE->getOperator() == OO_Subscript) {
      if (const FunctionDecl *FD = OCE->getDirectCallee();
          FD && isInPybindOrNanobindNamespace(FD)) {
        Found = true;
        IsPybind11 = isInPybind11Namespace(FD);
        return false;
      }
    }
    return true;
  }

  bool VisitCallExpr(CallExpr *CE) {
    const FunctionDecl *FD = CE->getDirectCallee();
    if (!FD || !FD->getIdentifier())
      return true;
    const StringRef Name = FD->getName();
    if (isInPybindOrNanobindNamespace(FD) &&
        (Name == "import" || Name == "import_" || Name == "cast" ||
         Name == "attr" || Name == "eval" || Name == "exec" ||
         Name == "getattr" || Name == "globals" || Name == "none" ||
         Name == "isinstance" || Name == "hasattr" || Name == "of")) {
      Found = true;
      IsPybind11 = isInPybind11Namespace(FD);
      return false;
    }
    if (!isa<CXXMethodDecl>(FD) && Name != "PyGILState_Check" &&
        (Name.starts_with("PyImport_") || Name.starts_with("PyCapsule_") ||
         Name.starts_with("PyObject_") || Name.starts_with("PyModule_") ||
         Name.starts_with("PyUnicode_") || Name.starts_with("PyDict_") ||
         Name.starts_with("PyList_") || Name.starts_with("PyTuple_") ||
         Name.starts_with("PyGILState_") || Name.starts_with("PyRun_") ||
         Name.starts_with("PyEval_") || Name.starts_with("PyLong_") ||
         Name.starts_with("PyBytes_") || Name == "Py_BuildValue")) {
      Found = true;
      return false;
    }
    return true;
  }

  bool VisitCXXConstructExpr(CXXConstructExpr *CCE) {
    const QualType QT = CCE->getType();
    const CXXRecordDecl *RD = QT.getCanonicalType()->getAsCXXRecordDecl();
    if (RD && RD->getName() == "NoDestructor") {
      if (const auto *CTSD = dyn_cast<ClassTemplateSpecializationDecl>(RD);
          CTSD && CTSD->getTemplateArgs().size() >= 1 &&
          CTSD->getTemplateArgs()[0].getKind() == TemplateArgument::Type) {
        const QualType InnerQT = CTSD->getTemplateArgs()[0].getAsType();
        const CXXRecordDecl *InnerRD =
            InnerQT.getCanonicalType()->getAsCXXRecordDecl();
        const bool IsMovingSameType =
            CCE->getNumArgs() == 1 && CCE->getArg(0)->isXValue() &&
            CCE->getArg(0)->getType().getCanonicalType().getUnqualifiedType() ==
                InnerQT.getCanonicalType().getUnqualifiedType();
        if ((CCE->getNumArgs() == 0 && isAllocatingOwningPyObject(InnerQT)) ||
            (CCE->getNumArgs() > 0 && !IsMovingSameType && InnerRD &&
             isInPybindOrNanobindNamespace(InnerRD) &&
             isOwningPyObject(InnerQT))) {
          Found = true;
          IsPybind11 = InnerRD && isInPybind11Namespace(InnerRD);
          return false;
        }
      }
    }
    const bool IsMoveCtor =
        CCE->getConstructor() && CCE->getConstructor()->isMoveConstructor();
    if (isGilScopedAcquire(QT) || isAllocatingOwningPyObject(QT) ||
        (CCE->getNumArgs() > 0 && !IsMoveCtor && RD &&
         isInPybindOrNanobindNamespace(RD) && isOwningPyObject(QT))) {
      Found = true;
      IsPybind11 = RD && isInPybind11Namespace(RD);
      return false;
    }
    return true;
  }
};

AST_MATCHER(Decl, isInPybindOrNanobind) {
  return isInPybindOrNanobindNamespace(&Node);
}

AST_MATCHER(QualType, ownsPyObject) { return containsOwningPyObject(Node); }

} // namespace

void StaticInitPythonCheck::registerMatchers(MatchFinder *Finder) {
  const auto GilSafeCallOnceType =
      hasCanonicalType(recordType(hasDeclaration(cxxRecordDecl(
          hasName("gil_safe_call_once_and_store"), isInPybindOrNanobind()))));
  const auto ModuleInitFunc = functionDecl(
      matchesName("^(::)?(pybind11_init_|PyInit_|nanobind_init_)"));

  const auto StaticVar =
      varDecl(anyOf(hasStaticStorageDuration(), hasThreadStorageDuration()),
              isDefinition(), unless(isConstexpr()),
              unless(isExpansionInSystemHeader()),
              unless(hasType(GilSafeCallOnceType)));

  // Case 1: Static-storage variables owning a Python object run their
  // destructor after Py_Finalize().
  Finder->addMatcher(varDecl(StaticVar, unless(hasType(referenceType())),
                             hasType(ownsPyObject()))
                         .bind("owning_static_var"),
                     this);

  // Case 2: Static initializers invoking Python risk __cxa_guard / GIL
  // lock-order deadlocks or running before Py_Initialize().
  Finder->addMatcher(varDecl(StaticVar,
                             unless(allOf(unless(hasType(referenceType())),
                                          hasType(ownsPyObject()))),
                             unless(hasDeclContext(ModuleInitFunc)),
                             hasInitializer(expr().bind("init_expr")))
                         .bind("init_static_var"),
                     this);
}

void StaticInitPythonCheck::check(const MatchFinder::MatchResult &Result) {
  if (const auto *VD = Result.Nodes.getNodeAs<VarDecl>("owning_static_var")) {
    if (VD->getTLSKind() != VarDecl::TLS_None) {
      diag(VD->getLocation(),
           "thread-local variable %0 owns a Python object whose destructor may "
           "run without the GIL or after 'Py_Finalize()'")
          << VD;
    } else {
      diag(VD->getLocation(),
           "static variable %0 owns a Python object whose destructor runs "
           "after 'Py_Finalize()'")
          << VD;
    }
    return;
  }

  const auto *VD = Result.Nodes.getNodeAs<VarDecl>("init_static_var");
  const auto *InitExpr = Result.Nodes.getNodeAs<Expr>("init_expr");
  if (!VD || !InitExpr)
    return;

  // Function-local `thread_local` variables have no `__cxa_guard` and
  // initialize lazily on first call in that thread.
  if (VD->getTLSKind() != VarDecl::TLS_None && !VD->isFileVarDecl())
    return;

  PythonCallFinder Finder;
  Finder.TraverseStmt(const_cast<Expr *>(InitExpr));
  if (!Finder.Found)
    return;

  if (VD->isStaticLocal() && VD->getTLSKind() == VarDecl::TLS_None &&
      Finder.IsPybind11) {
    diag(VD->getLocation(),
         "function-local static %0 invokes Python during initialization; "
         "use 'gil_safe_call_once_and_store'")
        << VD;
  } else {
    diag(VD->getLocation(),
         "%select{static|thread-local}0 variable %1 invokes Python during "
         "initialization")
        << (VD->getTLSKind() != VarDecl::TLS_None) << VD;
  }
}

} // namespace clang::tidy::pybind
