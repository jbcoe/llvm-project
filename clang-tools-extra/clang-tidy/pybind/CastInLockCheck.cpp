//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "CastInLockCheck.h"

#include "../utils/OptionsUtils.h"
#include "PybindUtils.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Attr.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/Expr.h"
#include "clang/AST/ExprCXX.h"
#include "clang/AST/Stmt.h"
#include "clang/AST/StmtCXX.h"
#include "clang/AST/Type.h"
#include "clang/ASTMatchers/ASTMatchFinder.h"
#include "clang/Basic/DiagnosticIDs.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

using namespace clang::ast_matchers;

namespace clang::tidy::pybind {

static constexpr char DefaultLockGuards[] = "::std::lock_guard;"
                                            "::std::unique_lock;"
                                            "::std::scoped_lock;"
                                            "::std::shared_lock;"
                                            "::absl::MutexLock;"
                                            "::absl::ReaderMutexLock;"
                                            "::absl::WriterMutexLock";

static bool isLockGuardType(QualType QT, ArrayRef<std::string> LockGuardsList) {
  if (QT.isNull())
    return false;
  const CXXRecordDecl *RD =
      QT.getNonReferenceType().getCanonicalType()->getAsCXXRecordDecl();
  if (!RD)
    return false;
  if (RD->hasAttr<ScopedLockableAttr>())
    return true;

  const std::string QualifiedName = getNormalizedQualifiedName(RD);
  const StringRef Name = RD->getName();

  for (const std::string &Item : LockGuardsList) {
    StringRef Trimmed = Item;
    const bool MatchQualified = Trimmed.consume_front("::");
    if (MatchQualified) {
      if (QualifiedName == Trimmed)
        return true;
    } else if (Name == Trimmed || QualifiedName == Trimmed) {
      return true;
    }
  }
  return false;
}

static bool isDeferredOrDefaultLock(const VarDecl *VD) {
  const Expr *Init = VD->getInit();
  if (!Init)
    return false;
  Init = Init->IgnoreImplicit()->IgnoreParens()->IgnoreImplicit();
  const auto *CCE = dyn_cast<CXXConstructExpr>(Init);
  if (!CCE)
    return false;
  if (CCE->getNumArgs() == 0) {
    // Only std::unique_lock and std::shared_lock are unlocked on default
    // construction; custom [[clang::scoped_lockable]] guards may lock a
    // global mutex on 0-arg construction.
    const CXXRecordDecl *RD = VD->getType()
                                  .getNonReferenceType()
                                  .getCanonicalType()
                                  ->getAsCXXRecordDecl();
    const std::string QName = getNormalizedQualifiedName(RD);
    return QName == "std::unique_lock" || QName == "std::shared_lock";
  }
  for (const Expr *Arg : CCE->arguments()) {
    const CXXRecordDecl *ArgRD = Arg->getType()
                                     .getNonReferenceType()
                                     .getCanonicalType()
                                     ->getAsCXXRecordDecl();
    if (ArgRD && ArgRD->getName() == "defer_lock_t")
      return true;
  }
  return false;
}

static const Stmt *getInitStmt(const Stmt *S) {
  if (!S)
    return nullptr;
  if (const auto *IS = dyn_cast<IfStmt>(S))
    return IS->getInit();
  if (const auto *SS = dyn_cast<SwitchStmt>(S))
    return SS->getInit();
  if (const auto *FS = dyn_cast<ForStmt>(S))
    return FS->getInit();
  if (const auto *FRS = dyn_cast<CXXForRangeStmt>(S))
    return FRS->getInit();
  return nullptr;
}

static const DeclStmt *getCondVarDeclStmt(const Stmt *S,
                                          const Stmt *ChildStmt) {
  if (!S)
    return nullptr;
  if (const auto *IS = dyn_cast<IfStmt>(S))
    return ChildStmt == IS->getElse() ? nullptr
                                      : IS->getConditionVariableDeclStmt();
  if (const auto *SS = dyn_cast<SwitchStmt>(S))
    return SS->getConditionVariableDeclStmt();
  if (const auto *WS = dyn_cast<WhileStmt>(S))
    return WS->getConditionVariableDeclStmt();
  if (const auto *FS = dyn_cast<ForStmt>(S))
    return FS->getConditionVariableDeclStmt();
  return nullptr;
}

static const Stmt *unwrapLabeledStmt(const Stmt *S) {
  while (S) {
    if (const auto *SC = dyn_cast<SwitchCase>(S))
      S = SC->getSubStmt();
    else if (const auto *LS = dyn_cast<LabelStmt>(S))
      S = LS->getSubStmt();
    else
      break;
  }
  return S;
}

struct HeldLockEntry {
  const VarDecl *Decl;
  bool AcquiredWhileGilReleased;
};

static void updateStateFromStmt(const Stmt *S,
                                ArrayRef<std::string> LockGuardsList,
                                SmallVectorImpl<HeldLockEntry> &HeldLocks,
                                bool &GilReleased) {
  S = unwrapLabeledStmt(S);
  if (!S)
    return;
  if (const auto *DS = dyn_cast<DeclStmt>(S)) {
    for (const Decl *D : DS->decls()) {
      const auto *VD = dyn_cast<VarDecl>(D);
      if (!VD)
        continue;
      if (isGilScopedRelease(VD->getType())) {
        GilReleased = true;
      } else if (isGilScopedAcquire(VD->getType())) {
        GilReleased = false;
      } else if (isLockGuardType(VD->getType(), LockGuardsList) &&
                 !isDeferredOrDefaultLock(VD)) {
        llvm::erase_if(HeldLocks,
                       [VD](const HeldLockEntry &E) { return E.Decl == VD; });
        HeldLocks.push_back({VD, GilReleased});
      }
    }
    return;
  }
  const auto *E = dyn_cast<Expr>(S);
  if (!E)
    return;
  E = E->IgnoreImplicit()->IgnoreParens()->IgnoreImplicit();
  const auto *MCE = dyn_cast<CXXMemberCallExpr>(E);
  if (!MCE)
    return;
  const CXXMethodDecl *MD = MCE->getMethodDecl();
  if (!MD || !MD->getIdentifier())
    return;
  const Expr *Obj = MCE->getImplicitObjectArgument();
  if (!Obj)
    return;
  const auto *DRE = dyn_cast<DeclRefExpr>(
      Obj->IgnoreImplicit()->IgnoreParens()->IgnoreImplicit());
  const auto *VD = DRE ? dyn_cast<VarDecl>(DRE->getDecl()) : nullptr;
  if (!VD || !isLockGuardType(VD->getType(), LockGuardsList))
    return;
  const StringRef Name = MD->getName();
  if (Name == "unlock" || Name == "Release" ||
      MD->hasAttr<ReleaseCapabilityAttr>()) {
    llvm::erase_if(HeldLocks,
                   [VD](const HeldLockEntry &E) { return E.Decl == VD; });
  } else if (Name == "lock" || MD->hasAttr<AcquireCapabilityAttr>()) {
    llvm::erase_if(HeldLocks,
                   [VD](const HeldLockEntry &E) { return E.Decl == VD; });
    HeldLocks.push_back({VD, GilReleased});
  }
}

static const VarDecl *findActiveLock(const Stmt *TargetStmt,
                                     ASTContext &Context,
                                     ArrayRef<std::string> LockGuardsList,
                                     bool IgnoreLocksAfterGilRelease = false) {
  SmallVector<std::pair<const Stmt *, const Stmt *>, 8> AncestorChain;
  DynTypedNode CurrentNode = DynTypedNode::create(*TargetStmt);
  while (true) {
    const auto Parents = Context.getParents(CurrentNode);
    if (Parents.empty())
      break;
    const DynTypedNode &ParentNode = Parents[0];
    if (ParentNode.get<FunctionDecl>())
      break;
    if (const auto *PS = ParentNode.get<Stmt>())
      AncestorChain.emplace_back(PS, CurrentNode.get<Stmt>());
    CurrentNode = ParentNode;
  }

  SmallVector<HeldLockEntry, 4> HeldLocks;
  bool GilReleased = false;
  for (const auto &[ParentStmt, ChildStmt] : llvm::reverse(AncestorChain)) {
    if (const auto *CS = dyn_cast<CompoundStmt>(ParentStmt)) {
      for (const Stmt *Sibling : CS->children()) {
        if (Sibling == ChildStmt)
          break;
        updateStateFromStmt(Sibling, LockGuardsList, HeldLocks, GilReleased);
      }
    } else {
      if (const Stmt *Init = getInitStmt(ParentStmt);
          Init && ChildStmt != Init) {
        updateStateFromStmt(Init, LockGuardsList, HeldLocks, GilReleased);
      }
      if (const DeclStmt *CondVar = getCondVarDeclStmt(ParentStmt, ChildStmt);
          CondVar && ChildStmt != CondVar) {
        updateStateFromStmt(CondVar, LockGuardsList, HeldLocks, GilReleased);
      }
    }
  }

  for (const HeldLockEntry &Entry : llvm::reverse(HeldLocks)) {
    if (!IgnoreLocksAfterGilRelease || !Entry.AcquiredWhileGilReleased)
      return Entry.Decl;
  }
  return nullptr;
}

CastInLockCheck::CastInLockCheck(StringRef Name, ClangTidyContext *Context)
    : ClangTidyCheck(Name, Context),
      RawLockGuards(Options.get("LockGuards", DefaultLockGuards)) {
  for (const StringRef S : utils::options::parseStringList(RawLockGuards))
    LockGuardsList.push_back(S.str());
}

void CastInLockCheck::storeOptions(ClangTidyOptions::OptionMap &Opts) {
  Options.store(Opts, "LockGuards", RawLockGuards);
}

namespace {

AST_MATCHER(Decl, isInPybindOrNanobind) {
  return isInPybindOrNanobindNamespace(&Node);
}

} // namespace

void CastInLockCheck::registerMatchers(MatchFinder *Finder) {
  const auto GilAcquireType = hasCanonicalType(recordType(hasDeclaration(
      cxxRecordDecl(hasName("gil_scoped_acquire"), isInPybindOrNanobind()))));

  Finder->addMatcher(
      callExpr(unless(cxxMemberCallExpr()),
               callee(functionDecl(hasName("cast"), isInPybindOrNanobind())))
          .bind("free_cast"),
      this);
  Finder->addMatcher(
      cxxMemberCallExpr(
          callee(cxxMethodDecl(hasName("cast"), isInPybindOrNanobind())))
          .bind("member_cast"),
      this);
  Finder->addMatcher(
      declStmt(forEach(varDecl(hasType(GilAcquireType)).bind("gil_acquire")))
          .bind("gil_decl_stmt"),
      this);
  Finder->addMatcher(cxxTemporaryObjectExpr(
                         hasType(GilAcquireType),
                         unless(hasAncestor(varDecl(hasType(GilAcquireType)))))
                         .bind("gil_temp"),
                     this);
}

void CastInLockCheck::check(const MatchFinder::MatchResult &Result) {
  if (const auto *GilVar = Result.Nodes.getNodeAs<VarDecl>("gil_acquire")) {
    const auto *DS = Result.Nodes.getNodeAs<DeclStmt>("gil_decl_stmt");
    if (!DS)
      return;
    if (const VarDecl *LockDecl =
            findActiveLock(DS, *Result.Context, LockGuardsList,
                           /*IgnoreLocksAfterGilRelease=*/true)) {
      const CXXRecordDecl *GilRD =
          GilVar->getType().getCanonicalType()->getAsCXXRecordDecl();
      const std::string GilTypeName =
          GilRD ? GilRD->getQualifiedNameAsString() : "gil_scoped_acquire";
      diag(GilVar->getLocation(),
           "do not acquire the GIL via '%0' while holding lock %1")
          << GilTypeName << LockDecl;
      diag(LockDecl->getLocation(), "lock %0 acquired here",
           DiagnosticIDs::Note)
          << LockDecl;
    }
    return;
  }

  if (const auto *GilTemp =
          Result.Nodes.getNodeAs<CXXTemporaryObjectExpr>("gil_temp")) {
    if (const VarDecl *LockDecl =
            findActiveLock(GilTemp, *Result.Context, LockGuardsList,
                           /*IgnoreLocksAfterGilRelease=*/true)) {
      const CXXRecordDecl *GilRD =
          GilTemp->getType().getCanonicalType()->getAsCXXRecordDecl();
      const std::string GilTypeName =
          GilRD ? GilRD->getQualifiedNameAsString() : "gil_scoped_acquire";
      diag(GilTemp->getExprLoc(),
           "do not acquire the GIL via '%0' while holding lock %1")
          << GilTypeName << LockDecl;
      diag(LockDecl->getLocation(), "lock %0 acquired here",
           DiagnosticIDs::Note)
          << LockDecl;
    }
    return;
  }

  const Expr *CastExpr = nullptr;
  std::string CastCalleeName;

  if (const auto *CE = Result.Nodes.getNodeAs<CallExpr>("free_cast")) {
    const FunctionDecl *FD = CE->getDirectCallee();
    CastExpr = CE;
    CastCalleeName =
        FD && isInNanobindNamespace(FD) ? "nanobind::cast" : "pybind11::cast";
  } else if (const auto *MCE =
                 Result.Nodes.getNodeAs<CXXMemberCallExpr>("member_cast")) {
    CastExpr = MCE;
    CastCalleeName = MCE->getMethodDecl()->getQualifiedNameAsString();
  }

  if (!CastExpr)
    return;

  if (const VarDecl *LockDecl =
          findActiveLock(CastExpr, *Result.Context, LockGuardsList)) {
    diag(CastExpr->getExprLoc(),
         "do not call '%0' while holding lock %1; release the lock before "
         "converting Python objects to avoid deadlocks with the Python "
         "garbage collector")
        << CastCalleeName << LockDecl;
    diag(LockDecl->getLocation(), "lock %0 acquired here", DiagnosticIDs::Note)
        << LockDecl;
  }
}

} // namespace clang::tidy::pybind
