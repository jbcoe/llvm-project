//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "CallGuardInitCheck.h"
#include "PybindUtils.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/AST/Expr.h"
#include "clang/AST/ExprCXX.h"
#include "clang/ASTMatchers/ASTMatchFinder.h"
#include "clang/ASTMatchers/ASTMatchers.h"
#include "clang/Lex/Lexer.h"
#include <optional>
#include <string>

using namespace clang::ast_matchers;

namespace clang::tidy::pybind {

namespace {

AST_MATCHER(Decl, isInPybindOrNanobind) {
  return isInPybindOrNanobindNamespace(&Node);
}

AST_MATCHER(CXXConstructExpr, constructsPybindPythonObject) {
  const QualType QT = Node.getType();
  return isOwningPyObject(QT) || isGilScopedAcquire(QT);
}

AST_MATCHER(Expr, isPybindInitExpr) {
  const Expr *E = Node.IgnoreImplicit()->IgnoreParens()->IgnoreImplicit();
  return isPybindInit(E) && !isNanobindNew(E);
}

AST_MATCHER(Expr, isCallGuardWithGilReleaseExpr) {
  const Expr *E = Node.IgnoreImplicit()->IgnoreParens()->IgnoreImplicit();
  return isCallGuardWithGilScopedRelease(E);
}

bool isPybindOrNanobindType(QualType QT) {
  if (QT.isNull())
    return false;
  QualType NonRefQT = QT.getNonReferenceType();
  const CXXRecordDecl *RD = NonRefQT.getCanonicalType()->getAsCXXRecordDecl();
  return (RD && isInPybindOrNanobindNamespace(RD)) ||
         containsOwningPyObject(NonRefQT);
}

const ClassTemplateSpecializationDecl *
getBoundClassSpec(const CXXMemberCallExpr *DefCall) {
  const Expr *ObjExpr = DefCall->getImplicitObjectArgument();
  if (!ObjExpr)
    return nullptr;
  QualType ObjQT = ObjExpr->getType();
  if (ObjQT->isPointerType())
    ObjQT = ObjQT->getPointeeType();
  const auto *ClassSpec = dyn_cast_or_null<ClassTemplateSpecializationDecl>(
      ObjQT.getNonReferenceType().getCanonicalType()->getAsCXXRecordDecl());
  if (!ClassSpec || !isInPybindOrNanobindNamespace(ClassSpec) ||
      ClassSpec->getName() != "class_")
    return nullptr;
  return ClassSpec;
}

/// Returns true if \p DefCall is called on a `class_<T, Options...>` that
/// specifies a trampoline alias subclass (an option derived from `T`).
bool boundClassHasAlias(const CXXMemberCallExpr *DefCall) {
  const ClassTemplateSpecializationDecl *ClassSpec = getBoundClassSpec(DefCall);
  if (!ClassSpec)
    return false;
  const TemplateArgumentList &TArgs = ClassSpec->getTemplateArgs();
  if (TArgs.size() < 2 || TArgs[0].getKind() != TemplateArgument::Type)
    return false;
  const CXXRecordDecl *ClassRD =
      TArgs[0].getAsType().getCanonicalType()->getAsCXXRecordDecl();
  if (!ClassRD || !ClassRD->hasDefinition())
    return false;

  auto IsAliasOpt = [&](QualType OptQT) -> bool {
    const CXXRecordDecl *OptRD =
        OptQT.getNonReferenceType().getCanonicalType()->getAsCXXRecordDecl();
    return OptRD && OptRD->hasDefinition() && OptRD != ClassRD &&
           OptRD->isDerivedFrom(ClassRD);
  };

  for (unsigned I = 1; I < TArgs.size(); ++I) {
    if (TArgs[I].getKind() == TemplateArgument::Type) {
      if (IsAliasOpt(TArgs[I].getAsType()))
        return true;
    } else if (TArgs[I].getKind() == TemplateArgument::Pack) {
      for (const TemplateArgument &PackArg : TArgs[I].pack_elements())
        if (PackArg.getKind() == TemplateArgument::Type &&
            IsAliasOpt(PackArg.getAsType()))
          return true;
    }
  }
  return false;
}

/// Returns true if \p ReturnQT is a standard or custom holder type
/// (`std::unique_ptr`, `std::shared_ptr`, `pybind11::memory::smart_holder`, or
/// a custom holder specified in `class_<T, Holder>`) that triggers
/// `v_h.type->init_instance(...)` inside
/// `pybind11::detail::initimpl::construct` while `call_guard` has released the
/// GIL.
bool isHolderReturnType(const CXXMemberCallExpr *DefCall, QualType ReturnQT) {
  if (ReturnQT.isNull() || ReturnQT->isPointerType() || ReturnQT->isVoidType())
    return false;
  const CXXRecordDecl *RD =
      ReturnQT.getNonReferenceType().getCanonicalType()->getAsCXXRecordDecl();
  if (!RD)
    return false;
  std::string QName = getNormalizedQualifiedName(RD);
  if (QName == "std::unique_ptr" || QName == "std::shared_ptr" ||
      QName == "pybind11::memory::smart_holder" ||
      QName == "pybind11::smart_holder")
    return true;

  const ClassTemplateSpecializationDecl *ClassSpec = getBoundClassSpec(DefCall);
  if (!ClassSpec)
    return false;
  const TemplateArgumentList &TArgs = ClassSpec->getTemplateArgs();
  if (TArgs.size() < 2 || TArgs[0].getKind() != TemplateArgument::Type)
    return false;
  const CXXRecordDecl *ClassRD =
      TArgs[0].getAsType().getCanonicalType()->getAsCXXRecordDecl();
  auto MatchesHolderOpt = [&](QualType OptQT) -> bool {
    const CXXRecordDecl *OptRD =
        OptQT.getNonReferenceType().getCanonicalType()->getAsCXXRecordDecl();
    if (!OptRD || OptRD != RD || OptRD == ClassRD)
      return false;
    if (ClassRD && ClassRD->hasDefinition() && OptRD->hasDefinition() &&
        OptRD->isDerivedFrom(ClassRD))
      return false;
    return true;
  };
  for (unsigned I = 1; I < TArgs.size(); ++I) {
    if (TArgs[I].getKind() == TemplateArgument::Type) {
      if (MatchesHolderOpt(TArgs[I].getAsType()))
        return true;
    } else if (TArgs[I].getKind() == TemplateArgument::Pack) {
      for (const TemplateArgument &PackArg : TArgs[I].pack_elements())
        if (PackArg.getKind() == TemplateArgument::Type &&
            MatchesHolderOpt(PackArg.getAsType()))
          return true;
    }
  }
  return false;
}

/// Extracts the callable's `FunctionDecl` from a factory argument passed to
/// `py::init(factory)`.
const FunctionDecl *getFactoryCallableDecl(const Expr *FactoryArg) {
  const Expr *E =
      FactoryArg->IgnoreImplicit()->IgnoreParens()->IgnoreImplicit();
  if (const auto *LE = dyn_cast<LambdaExpr>(E))
    return LE->getCallOperator();
  if (const auto *UO = dyn_cast<UnaryOperator>(E);
      UO && UO->getOpcode() == UO_AddrOf)
    E = UO->getSubExpr()->IgnoreImplicit()->IgnoreParens()->IgnoreImplicit();
  if (const auto *DRE = dyn_cast<DeclRefExpr>(E)) {
    if (const auto *FD = dyn_cast<FunctionDecl>(DRE->getDecl()))
      return FD;
    if (const auto *VD = dyn_cast<VarDecl>(DRE->getDecl())) {
      const CXXRecordDecl *RD = VD->getType()
                                    .getNonReferenceType()
                                    .getCanonicalType()
                                    ->getAsCXXRecordDecl();
      if (RD && RD->isLambda())
        return RD->getLambdaCallOperator();
    }
  }
  return nullptr;
}

bool hasPybindTemplateArg(const TemplateArgumentList &TArgs) {
  for (unsigned I = 0; I < TArgs.size(); ++I) {
    const TemplateArgument &TA = TArgs[I];
    if (TA.getKind() == TemplateArgument::Type &&
        isPybindOrNanobindType(TA.getAsType()))
      return true;
    if (TA.getKind() == TemplateArgument::Pack) {
      for (const TemplateArgument &PackArg : TA.pack_elements())
        if (PackArg.getKind() == TemplateArgument::Type &&
            isPybindOrNanobindType(PackArg.getAsType()))
          return true;
    }
  }
  return false;
}

/// Returns true if \p InitArg + `call_guard<gil_scoped_release>` runs
/// Python/pybind11 internals or Python-object parameters without the GIL.
bool isUnsafeCallGuardOnInit(const CXXMemberCallExpr *DefCall,
                             const Expr *InitArg) {
  if (boundClassHasAlias(DefCall))
    return true;

  if (const auto *InitCall = dyn_cast<CallExpr>(InitArg)) {
    const FunctionDecl *Callee = InitCall->getDirectCallee();
    if (!Callee || !Callee->getIdentifier())
      return false;
    if (Callee->getName() == "init_alias")
      return true;

    // Direct `py::init<Args...>()`: `cpp_function::dispatcher` calls
    // `init_instance` after `call_guard` re-acquires the GIL, so only flag
    // Python-object args.
    if (InitCall->getNumArgs() == 0) {
      const TemplateArgumentList *TArgs =
          Callee->getTemplateSpecializationArgs();
      return TArgs && hasPybindTemplateArg(*TArgs);
    }

    // Factory `py::init(func)` / `py::init(func, alias_func)`.
    for (const Expr *FactoryArg : InitCall->arguments()) {
      const FunctionDecl *FD = getFactoryCallableDecl(FactoryArg);
      if (!FD)
        continue;
      if (isHolderReturnType(DefCall, FD->getReturnType()))
        return true;
      for (const ParmVarDecl *Param : FD->parameters())
        if (isPybindOrNanobindType(Param->getType()))
          return true;
    }
    return false;
  }

  // `nanobind::init<Args...>()`: only flag Python-object args on non-alias
  // classes.
  QualType InitQT = InitArg->getType().getNonReferenceType().getCanonicalType();
  if (const auto *CTSD = dyn_cast_or_null<ClassTemplateSpecializationDecl>(
          InitQT->getAsCXXRecordDecl()))
    return hasPybindTemplateArg(CTSD->getTemplateArgs());
  return false;
}

std::optional<std::string>
extractSingleCallGuardTypeText(const Expr *CallGuardArg,
                               const SourceManager &SM,
                               const LangOptions &LangOpts) {
  if (!isa<CXXConstructExpr>(CallGuardArg) &&
      !isa<CXXFunctionalCastExpr>(CallGuardArg))
    return std::nullopt;

  QualType QT =
      CallGuardArg->getType().getNonReferenceType().getCanonicalType();
  const auto *CTSD = dyn_cast_or_null<ClassTemplateSpecializationDecl>(
      QT->getAsCXXRecordDecl());
  if (!CTSD || CTSD->getName() != "call_guard")
    return std::nullopt;

  const TemplateArgumentList &TArgs = CTSD->getTemplateArgs();
  if (TArgs.size() != 1 || TArgs[0].getKind() != TemplateArgument::Pack ||
      TArgs[0].pack_size() != 1)
    return std::nullopt;

  StringRef Text = Lexer::getSourceText(
      CharSourceRange::getTokenRange(CallGuardArg->getSourceRange()), SM,
      LangOpts);
  size_t LT = Text.find('<');
  size_t GT = Text.rfind('>');
  if (LT == StringRef::npos || GT == StringRef::npos || GT <= LT + 1)
    return std::nullopt;

  StringRef GuardText = Text.slice(LT + 1, GT).trim();
  return GuardText.empty() ? std::nullopt : std::optional(GuardText.str());
}

std::optional<FixItHint> buildRemoveArgFixIt(const CXXMemberCallExpr *DefCall,
                                             const Expr *RawGuardArg,
                                             const SourceManager &SM,
                                             const LangOptions &LangOpts) {
  unsigned NumArgs = DefCall->getNumArgs();
  if (NumArgs < 2)
    return std::nullopt;

  unsigned GuardIdx = NumArgs;
  for (unsigned I = 0; I < NumArgs; ++I) {
    if (DefCall->getArg(I) == RawGuardArg) {
      GuardIdx = I;
      break;
    }
  }
  if (GuardIdx >= NumArgs)
    return std::nullopt;

  SourceLocation Start =
      GuardIdx > 0
          ? Lexer::getLocForEndOfToken(
                DefCall->getArg(GuardIdx - 1)->getEndLoc(), 0, SM, LangOpts)
          : DefCall->getArg(0)->getBeginLoc();
  SourceLocation End =
      GuardIdx > 0
          ? Lexer::getLocForEndOfToken(DefCall->getArg(GuardIdx)->getEndLoc(),
                                       0, SM, LangOpts)
          : DefCall->getArg(1)->getBeginLoc();
  if (Start.isInvalid() || End.isInvalid() || Start.isMacroID() ||
      End.isMacroID())
    return std::nullopt;
  return FixItHint::CreateRemoval(CharSourceRange::getCharRange(Start, End));
}

} // namespace

void CallGuardInitCheck::registerMatchers(MatchFinder *Finder) {
  Finder->addMatcher(
      cxxMemberCallExpr(
          callee(cxxMethodDecl(hasName("def"), isInPybindOrNanobind())),
          hasAnyArgument(expr(isPybindInitExpr()).bind("init_arg")),
          hasAnyArgument(
              expr(isCallGuardWithGilReleaseExpr()).bind("call_guard_arg")))
          .bind("def_call"),
      this);
}

void CallGuardInitCheck::check(const MatchFinder::MatchResult &Result) {
  const auto *DefCall = Result.Nodes.getNodeAs<CXXMemberCallExpr>("def_call");
  const auto *RawInitArg = Result.Nodes.getNodeAs<Expr>("init_arg");
  const auto *RawGuardArg = Result.Nodes.getNodeAs<Expr>("call_guard_arg");
  if (!DefCall || !RawInitArg || !RawGuardArg)
    return;

  const Expr *InitArg =
      RawInitArg->IgnoreImplicit()->IgnoreParens()->IgnoreImplicit();
  const Expr *CallGuardArg =
      RawGuardArg->IgnoreImplicit()->IgnoreParens()->IgnoreImplicit();

  if (!isUnsafeCallGuardOnInit(DefCall, InitArg))
    return;

  const auto *InitCall = dyn_cast<CallExpr>(InitArg);
  const bool IsFactoryInit = InitCall && InitCall->getNumArgs() > 0;
  auto Diag =
      diag(CallGuardArg->getExprLoc(),
           "do not use 'call_guard' with a GIL-releasing guard on 'init'; "
           "release the GIL inside the %select{C++ constructor|factory "
           "function body}0 instead")
      << IsFactoryInit;

  // Emit a FixIt for single-guard `py::init([](...) { ... })` factory lambdas
  // that are not in a macro or template instantiation and do not touch Python
  // objects or reference/declare an identifier named `release`.
  if (DefCall->getBeginLoc().isMacroID() ||
      InitArg->getBeginLoc().isMacroID() || InitArg->getEndLoc().isMacroID() ||
      CallGuardArg->getBeginLoc().isMacroID() ||
      CallGuardArg->getEndLoc().isMacroID())
    return;

  if (!match(expr(isInTemplateInstantiation()), *DefCall, *Result.Context)
           .empty())
    return;

  if (!InitCall || InitCall->getNumArgs() != 1)
    return;

  const auto *Lambda = dyn_cast<LambdaExpr>(
      InitCall->getArg(0)->IgnoreImplicit()->IgnoreParens()->IgnoreImplicit());
  if (!Lambda)
    return;

  const CXXMethodDecl *CallOp = Lambda->getCallOperator();
  const auto *Body = dyn_cast_or_null<CompoundStmt>(Lambda->getBody());
  if (!CallOp || !Body || Body->getLBracLoc().isInvalid() ||
      Body->getLBracLoc().isMacroID())
    return;

  for (const ParmVarDecl *Param : CallOp->parameters())
    if (isPybindOrNanobindType(Param->getType()) ||
        Param->getName() == "release")
      return;

  for (const LambdaCapture &Cap : Lambda->captures())
    if (Cap.capturesVariable() && Cap.getCapturedVar()->getName() == "release")
      return;

  const auto UnsafeInLambda = stmt(
      anyOf(hasDescendant(callExpr(callee(decl(isInPybindOrNanobind())))),
            hasDescendant(cxxConstructExpr(constructsPybindPythonObject())),
            hasDescendant(varDecl(hasName("release"))),
            hasDescendant(declRefExpr(to(namedDecl(hasName("release")))))));
  if (!match(UnsafeInLambda, *Body, *Result.Context).empty())
    return;

  const SourceManager &SM = *Result.SourceManager;
  const LangOptions &LangOpts = getLangOpts();

  std::optional<std::string> GuardText =
      extractSingleCallGuardTypeText(CallGuardArg, SM, LangOpts);
  std::optional<FixItHint> RemoveGuard =
      buildRemoveArgFixIt(DefCall, RawGuardArg, SM, LangOpts);
  if (!GuardText || !RemoveGuard)
    return;

  SourceLocation InsertLoc =
      Lexer::getLocForEndOfToken(Body->getLBracLoc(), 0, SM, LangOpts);
  if (InsertLoc.isInvalid() || InsertLoc.isMacroID())
    return;

  Diag << FixItHint::CreateInsertion(InsertLoc, " " + *GuardText + " release;")
       << *RemoveGuard;
}

} // namespace clang::tidy::pybind
