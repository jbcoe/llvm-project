set(LLVM_LINK_COMPONENTS
  support
  FrontendOpenMP
  )

add_clang_library(clangTidyPybindModule STATIC
  CallGuardInitCheck.cpp
  CastInLockCheck.cpp
  PybindTidyModule.cpp
  PybindUtils.cpp
  StaticInitPythonCheck.cpp

  LINK_LIBS
  clangTidy
  clangTidyUtils

  DEPENDS
  omp_gen
  ClangDriverOptions
  )

clang_target_link_libraries(clangTidyPybindModule
  PRIVATE
  clangAST
  clangASTMatchers
  clangBasic
  clangLex
  )
