// select_symbolize.cpp
// Clang/LLVM 6.0, C++11.

#include <clang/AST/AST.h>
#include <clang/AST/PrettyPrinter.h>
#include <clang/AST/RecursiveASTVisitor.h>
#include <clang/Basic/DiagnosticOptions.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Basic/TargetInfo.h>
#include <clang/Basic/TargetOptions.h>
#include <clang/Driver/Compilation.h>
#include <clang/Driver/Driver.h>
#include <clang/Driver/Job.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Frontend/CompilerInvocation.h>
#include <clang/Frontend/TextDiagnosticPrinter.h>
#include <clang/Lex/Lexer.h>
#include <clang/Lex/Preprocessor.h>
#include <clang/Parse/ParseAST.h>
#include <clang/Rewrite/Core/Rewriter.h>

#include <llvm/ADT/SmallString.h>
#include <llvm/Config/llvm-config.h>
#include <llvm/Support/CommandLine.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/Host.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/raw_ostream.h>

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdlib>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include <sstream>

using namespace clang;

#if LLVM_VERSION_MAJOR >= 7
#define SS_OPENFLAG llvm::sys::fs::OF_None
#else
#define SS_OPENFLAG llvm::sys::fs::F_None
#endif

// ===== CLI =====
static llvm::cl::opt<std::string>
    OptMission("mission", llvm::cl::desc("symbolize | cfc | ms_sym"),
               llvm::cl::init(""));

static llvm::cl::opt<std::string>
    OptAssume("assume",
              llvm::cl::desc("expr for klee_assume/assert (cfc: default=1)"),
              llvm::cl::init(""));

static llvm::cl::opt<std::string>
    OptBase("base",
            llvm::cl::desc("optional base for klee_track(base, \"base\")"),
            llvm::cl::init(""));

static llvm::cl::opt<int>
    OptLoc("loc",
           llvm::cl::desc("line number for cfc (insert klee_assume at EXACT "
                          "this line in original)"),
           llvm::cl::init(-1));

static llvm::cl::opt<std::string>
    OptFuncName("func-name",
                llvm::cl::desc("target function name (required in symbolize)"),
                llvm::cl::init(""));

static llvm::cl::opt<std::string> OptDesignatedVars(
    "designated-vars",
    llvm::cl::desc("comma-separated designated vars to force into cfcVars"),
    llvm::cl::init(""));

static llvm::cl::opt<std::string>
    OptLowfatVar("lowfat-var",
                 llvm::cl::desc("LOWFAT variable name for ms_sym mission"),
                 llvm::cl::init(""));

static llvm::cl::opt<std::string> OptRealVar(
    "real-var",
    llvm::cl::desc("Real variable name for ms_sym mission (optional)"),
    llvm::cl::init(""));

// static llvm::cl::opt<std::string> OptLowfatVar(
//     "lowfat-var",
//     llvm::cl::desc("Single LOWFAT variable that needs extern declaration
//     (from different file)"), llvm::cl::init(""));

// ===== util =====
static std::vector<std::string> SplitExtraArgs(const std::string &s) {
  std::vector<std::string> out;
  std::string cur;
  bool in_single = false, in_double = false, esc = false;

  for (char c : s) {
    if (esc) {
      cur.push_back(c);
      esc = false;
      continue;
    }

    if (c == '\\') {
      esc = true;
      continue;
    }

    if (c == '"' && !in_single) {
      in_double = !in_double;
      continue;
    }

    if (c == '\'' && !in_double) {
      in_single = !in_single;
      continue;
    }

    if (!in_single && !in_double && std::isspace((unsigned char)c)) {
      if (!cur.empty()) {
        out.push_back(cur);
        cur.clear();
      }
      continue;
    }

    cur.push_back(c);
  }

  if (!cur.empty())
    out.push_back(cur);

  return out;
}

// Insert extern declaration for a single LOWFAT variable at function body start
static void InsertLowfatExtern(Rewriter &R, CompilerInstance &CI,
                               const FunctionDecl *FD,
                               const std::string &lowfatVar) {
  if (lowfatVar.empty() || !FD) {
    return;
  }

  const Stmt *Body = FD->getBody();
  if (!Body) {
    return;
  }

  SourceManager &SM = CI.getSourceManager();
  LangOptions &LO = CI.getLangOpts();

  SourceLocation insertLoc;
  if (const CompoundStmt *CS = llvm::dyn_cast<CompoundStmt>(Body)) {
    SourceLocation lBrace = SM.getFileLoc(CS->getLBracLoc());
    insertLoc = Lexer::getLocForEndOfToken(lBrace, 0, SM, LO);
  } else {
    insertLoc = SM.getFileLoc(Body->getSourceRange().getBegin());
  }

  // llvm:errs() << "kvvak test\n\n\n\n\n";
  if (insertLoc.isInvalid()) {
    return;
  }

  // llvm:errs() << "kvvak test\n\n\n\n\n";

  std::string externDecl = "\n    /*M_SIZE_G*/ extern size_t " + lowfatVar + ";";
  R.InsertText(insertLoc, externDecl, true, true);

  llvm::errs() << "[LOWFAT EXTERN] Inserted extern for " << lowfatVar << " in "
               << FD->getNameAsString() << "()\n";
}

static inline bool NeedsAlias(const std::string &v) {
  return v.find("->") != std::string::npos ||
         v.find('.') != std::string::npos || v.find('[') != std::string::npos ||
         v.find(']') != std::string::npos || v.find('+') != std::string::npos ||
         v.find('-') != std::string::npos || v.find('*') != std::string::npos ||
         v.find('/') != std::string::npos || v.find('%') != std::string::npos;
}

static std::string SafeName(const std::string &v) {
  std::string s = v;
  // Replace -> first (before single -)
  for (size_t p = 0; (p = s.find("->", p)) != std::string::npos;)
    s.replace(p, 2, "_");

  // Replace all special characters with _
  for (size_t p = 0; (p = s.find('.', p)) != std::string::npos;)
    s.replace(p, 1, "_");
  for (size_t p = 0; (p = s.find('[', p)) != std::string::npos;)
    s.replace(p, 1, "_");
  for (size_t p = 0; (p = s.find(']', p)) != std::string::npos;)
    s.replace(p, 1, "_");
  for (size_t p = 0; (p = s.find('+', p)) != std::string::npos;)
    s.replace(p, 1, "_");
  for (size_t p = 0; (p = s.find('-', p)) != std::string::npos;)
    s.replace(p, 1, "_");
  for (size_t p = 0; (p = s.find('*', p)) != std::string::npos;)
    s.replace(p, 1, "_");
  for (size_t p = 0; (p = s.find('/', p)) != std::string::npos;)
    s.replace(p, 1, "_");
  for (size_t p = 0; (p = s.find('%', p)) != std::string::npos;)
    s.replace(p, 1, "_");

  // Remove all spaces
  s.erase(std::remove(s.begin(), s.end(), ' '), s.end());
  s.erase(std::remove(s.begin(), s.end(), '\t'), s.end());
  return s;
}

static std::string BuildKvTopDecls(const std::set<std::string> &Vars) {
  std::string out;

  for (const auto &v : Vars) {
    if (!NeedsAlias(v)){
      continue;
    }

    out += "long long kvvak_" + SafeName(v) + " = 0;\n";
  }

  return out;
}

static std::string BuildKvAssigns(const std::set<std::string> &Vars) {
  std::string out;

  for (const auto &v : Vars) {
    if (!NeedsAlias(v)) {
        continue;
    }

    // out += "kvvak_" + SafeName(v) + " = (" + v + ");\n";
    out += "if(!klee_is_symbolic(" + v + ")) " + "(" + v + ") = " + "kvvak_" + SafeName(v) + ";\n";
  }

  return out;
}

static std::string BuildCallsStmt(const std::set<std::string> &Vars) {
  std::string out;

  if (!OptBase.empty()) {
    out += "klee_track(" + OptBase + ",\"" + OptBase + "\");\n";
  }

  for (const auto &v : Vars) {
    if (NeedsAlias(v)) {
      std::string alias = "kvvak_" + SafeName(v);
      out += "klee_is_symbolic(" + alias +
             ") ? (void)0 : klee_make_symbolic(&" + alias + ", sizeof(" +
             alias + "), \"" + v + "\");\n";
    } else {
      out += "klee_is_symbolic(" + v + ") ? (void)0 : klee_make_symbolic(&" +
             v + ", sizeof(" + v + "), \"" + v + "\");\n";
    }
  }

  return out;
}

static std::string BuildCallsComma(const std::set<std::string> &Vars) {
  std::string s;
  auto add = [&](const std::string &p) {
    if (!s.empty()) {
      s += ", ";
    }
    s += p;
  };

  if (!OptBase.empty()) {
    add("klee_track(" + OptBase + ",\"" + OptBase + "\")");
  }
  for (const auto &v : Vars) {
    if (NeedsAlias(v)) {
      std::string alias = "kvvak_" + SafeName(v);
      add("klee_is_symbolic(" + alias + ") ? (void)0 : klee_make_symbolic(&" +
          alias + ", sizeof(" + alias + "), \"" + v + "\")");
    } else {
      add("klee_is_symbolic(" + v + ") ? (void)0 : klee_make_symbolic(&" + v +
          ", sizeof(" + v + "), \"" + v + "\")");
    }
  }
  return s;
}

// ===== globals for offsets =====
static std::vector<unsigned> gAssignOffA, gAssignOffB;

// ===== token record & lex =====
struct Tok {
  std::string Spelling;
  SourceLocation Loc;
  tok::TokenKind Kind;
};

static bool TokenSpanInBForRange(CompilerInstance &CI,
                                 const std::vector<Tok> &BToks, SourceRange SR,
                                 int &bS, int &bE) {
  SourceManager &SM = CI.getSourceManager();
  LangOptions &LO = CI.getLangOpts();

  SourceLocation B = SM.getFileLoc(SR.getBegin());
  SourceLocation E = Lexer::getLocForEndOfToken(SM.getFileLoc(SR.getEnd()), 0, SM, LO);

  bS = -1;
  bE = -1;

  for (int i = 0; i < (int)BToks.size(); ++i) {
    SourceLocation L = SM.getFileLoc(BToks[i].Loc);
    if (!SM.isBeforeInTranslationUnit(L, B) &&
        SM.isBeforeInTranslationUnit(L, E)) {
      if (bS < 0) {
        bS = i;
      }
      bE = i + 1;
    }
  }

  return (bS >= 0 && bE > bS);
}


static bool CondTextChanged_ByContigMatch(
    const std::vector<Tok> &AToks, const std::vector<Tok> &BToks, int bS,
    int bE, const std::vector<std::pair<int, int>> *eq = nullptr) {
  int n = bE - bS;
  if (n <= 0) {
    return false;
  }

  // If eq mapping is provided, use position-aware matching
  if (eq != nullptr) {
    // Find the corresponding A token indices for B's [bS, bE) range
    std::vector<int> aMapped;
    for (const auto &p : *eq) {
      if (p.second >= bS && p.second < bE) {
        aMapped.push_back(p.first);
      }
    }

    // If all B tokens are mapped and they form a contiguous sequence in A
    if ((int)aMapped.size() == n) {
      std::sort(aMapped.begin(), aMapped.end());
      bool contiguous = true;
      for (int i = 1; i < (int)aMapped.size(); ++i) {
        if (aMapped[i] != aMapped[i - 1] + 1) {
          contiguous = false;
          break;
        }
      }

      if (contiguous) {
        // Check if tokens are identical
        int aStart = aMapped[0];
        bool identical = true;
        for (int k = 0; k < n; ++k) {
          if (AToks[aStart + k].Kind != BToks[bS + k].Kind ||
              AToks[aStart + k].Spelling != BToks[bS + k].Spelling) {
            identical = false;
            break;
          }
        }
        if (identical)
          return false; // Not changed
      }
    }

    // Otherwise, it's changed (newly added, modified, or not mapped)
    return true;
  }

  // Fallback to original behavior if eq is not provided
  for (int i = 0; i + n <= (int)AToks.size(); ++i) {
    bool ok = true;
    for (int k = 0; k < n; ++k) {
      if (AToks[i + k].Kind != BToks[bS + k].Kind ||
          AToks[i + k].Spelling != BToks[bS + k].Spelling) {
        ok = false;
        break;
      }
    }
    if (ok) {
      return false;
    }
  }
  return true;
}

static void RemoveAssumeTokens(std::vector<Tok> &T) {
  std::vector<Tok> out;

  for (size_t i = 0; i < T.size();) {
    if (T[i].Kind == tok::identifier && T[i].Spelling == "klee_assume_c") {
      size_t j = i + 1;
      int paren = 0;
      bool seenL = false;

      for (; j < T.size(); ++j) {
        if (T[j].Kind == tok::l_paren) {
          ++paren;
          seenL = true;
        } else if (T[j].Kind == tok::r_paren) {
          if (paren > 0) {
            --paren;
          }
        } else if (T[j].Kind == tok::semi && seenL && paren == 0) {
          ++j;
          break;
        }
      }

      i = j;
      continue;
    }

    out.push_back(T[i++]);
  }

  T.swap(out);
}

static bool LexFile(CompilerInstance &CI, const FileEntry *FE,
                    std::vector<Tok> &Out) {
  SourceManager &SM = CI.getSourceManager();
  FileID FID = SM.getOrCreateFileID(FE, SrcMgr::C_User);
  bool Invalid = false;
  StringRef Code = SM.getBufferData(FID, &Invalid);

  if (Invalid) {
    return false;
  }

  SourceLocation B = SM.getLocForStartOfFile(FID);
  LangOptions LO = CI.getLangOpts();
  Lexer L(B, LO, Code.begin(), Code.begin(), Code.end());
  Token T;

  while (!L.LexFromRawLexer(T)) {
    if (T.is(tok::eof) || T.is(tok::unknown)) {
      continue;
    }
    if (T.is(tok::comment) || T.is(tok::hash) || T.is(tok::hashhash)) {
      continue;
    }

    if (T.is(tok::raw_identifier)) {
      const char *TokStart = Code.data() + SM.getFileOffset(T.getLocation());
      IdentifierInfo &II = CI.getPreprocessor().getIdentifierTable().get(StringRef(TokStart, T.getLength()));
      T.setIdentifierInfo(&II);
      T.setKind(II.getTokenID());
    }

    Tok AT;
    AT.Kind = T.getKind();
    AT.Loc = T.getLocation();
    AT.Spelling = Lexer::getSpelling(T, SM, LO);
    Out.push_back(AT);
  }

  return true;
}

// ===== edits & LCS =====
struct Edit {
  int aS, aE, bS, bE;
};

struct Range {
  SourceLocation B, E;
};

static inline bool TokEq(const Tok &x, const Tok &y) {
  return x.Kind == y.Kind && x.Spelling == y.Spelling;
}

static void lcsForward(const std::vector<Tok> &A, int a0, int aMid,
                       const std::vector<Tok> &B, int b0, int bM,
                       std::vector<int> &L1) {
  const int m = bM - b0;
  std::vector<int> prev(m + 1, 0), curr(m + 1, 0);

  for (int i = a0; i < aMid; ++i) {
    for (int j = 0; j < m; ++j) {
      curr[j + 1] = TokEq(A[i], B[b0 + j]) ? prev[j] + 1 : std::max(prev[j + 1], curr[j]);
    }
    std::swap(prev, curr);
  }

  L1 = prev;
}

static void lcsBackward(const std::vector<Tok> &A, int aMid, int aN,
                        const std::vector<Tok> &B, int b0, int bM,
                        std::vector<int> &L2) {
  const int m = bM - b0;
  std::vector<int> prev(m + 1, 0), curr(m + 1, 0);

  for (int i = aN - 1; i >= aMid; --i) {
    for (int j = m - 1; j >= 0; --j) {
      curr[j] = TokEq(A[i], B[b0 + j]) ? 1 + prev[j + 1] : std::max(prev[j], curr[j + 1]);
    }
    std::swap(prev, curr);
  }

  L2.assign(m + 1, 0);
  for (int j = 0; j <= m; ++j) {
    L2[j] = prev[j];
  }
}

static void lcsHirschberg(const std::vector<Tok> &A, int a0, int aN,
                          const std::vector<Tok> &B, int b0, int bM,
                          std::vector<std::pair<int, int>> &eq) {
  const int n = aN - a0, m = bM - b0;

  if (n == 0 || m == 0) {
    return;
  }

  if (n == 1) {
    for (int j = b0; j < bM; ++j) {
      if (TokEq(A[a0], B[j])) {
        eq.emplace_back(a0, j);
        break;
      }
    }
    return;
  }

  int aMid = a0 + n / 2;
  std::vector<int> L1, L2;
  lcsForward(A, a0, aMid, B, b0, bM, L1);
  lcsBackward(A, aMid, aN, B, b0, bM, L2);

  int bestK = 0, best = -1;
  for (int k = 0; k <= m; ++k) {
    int v = L1[k] + L2[k];
    if (v > best) {
      best = v;
      bestK = k;
    }
  }

  int bMid = b0 + bestK;
  lcsHirschberg(A, a0, aMid, B, b0, bMid, eq);
  lcsHirschberg(A, aMid, aN, B, bMid, bM, eq);
}

static std::vector<Edit>
DiffTokens(const std::vector<Tok> &A, const std::vector<Tok> &B,
           std::vector<std::pair<int, int>> *outEq = nullptr) {
  std::vector<std::pair<int, int>> eq;
  eq.reserve(std::min(A.size(), B.size()));
  lcsHirschberg(A, 0, (int)A.size(), B, 0, (int)B.size(), eq);

  if (outEq) {
    *outEq = eq;
  }

  std::vector<Edit> edits;
  int ai = 0, bi = 0;

  for (size_t i = 0; i < eq.size(); ++i) {
    int ei = eq[i].first, ej = eq[i].second;
    if (ai < ei || bi < ej) {
      edits.push_back(Edit{ai, ei, bi, ej});
    }
    ai = ei + 1;
    bi = ej + 1;
  }

  if (ai < (int)A.size() || bi < (int)B.size()) {
    edits.push_back(Edit{ai, (int)A.size(), bi, (int)B.size()});
  }

  return edits;
}

static std::vector<Range> ToMergedRanges(const std::vector<Tok> &BToks,
                                         const std::vector<Edit> &Edits,
                                         SourceManager &SM,
                                         const LangOptions &LO) {
  std::vector<Range> Rs;
  for (const Edit &e : Edits) {
    if (e.bS == e.bE) {
      continue;
    }
    SourceLocation b = SM.getFileLoc(BToks[e.bS].Loc);
    SourceLocation last = SM.getFileLoc(BToks[e.bE - 1].Loc);
    SourceLocation endAfter = Lexer::getLocForEndOfToken(last, 0, SM, LO);
    Rs.push_back(Range{b, endAfter});
  }

  if (Rs.empty()) {
    return Rs;
  }

  std::sort(Rs.begin(), Rs.end(), [&](const Range &x, const Range &y) {
    return SM.isBeforeInTranslationUnit(x.B, y.B);
  });

  std::vector<Range> M;
  M.push_back(Rs[0]);

  for (size_t i = 1; i < Rs.size(); ++i) {
    Range &cur = M.back();
    const Range &nx = Rs[i];
    if (!SM.isBeforeInTranslationUnit(cur.E, nx.B)) {
      if (SM.isBeforeInTranslationUnit(cur.E, nx.E)) {
        cur.E = nx.E;
      }
    } else {
      M.push_back(nx);
    }
  }
  return M;
}

// ===== TU wrapper =====
struct TU {
  std::unique_ptr<CompilerInstance> CI;
  const FileEntry *FE;
  TU() : FE(NULL) {}
};

static std::unique_ptr<CompilerInstance>
makeCI_withDriver(const std::vector<std::string> &DriverArgs) {
  auto *DiagOpts = new DiagnosticOptions();
  auto *DiagClient = new TextDiagnosticPrinter(llvm::errs(), DiagOpts);
  IntrusiveRefCntPtr<DiagnosticIDs> DiagID(new DiagnosticIDs());
  IntrusiveRefCntPtr<DiagnosticsEngine> Diags(new DiagnosticsEngine(DiagID, DiagOpts, DiagClient));

  std::vector<std::string> DArgs = DriverArgs;
  DArgs.push_back("-fsyntax-only");

  std::string ResourceDir = CompilerInvocation::GetResourcesPath("clang", (void *)&makeCI_withDriver);
  if (const char *env = std::getenv("CLANG_RESOURCE_DIR")) {
    ResourceDir = env;
  }
  if (!ResourceDir.empty() && llvm::sys::fs::exists(ResourceDir)) {
    bool hasRes = false;
    for (auto &a : DArgs) {
      if (a == "-resource-dir") {
        hasRes = true;
        break;
      }
    }
    if (!hasRes) {
      DArgs.push_back("-resource-dir");
      DArgs.push_back(ResourceDir);
    }
  }

  llvm::SmallVector<const char *, 32> Argv;
  const std::string DriverProg = "clang";
  Argv.push_back(DriverProg.c_str());
  for (auto &a : DArgs) {
    Argv.push_back(a.c_str());
  }

  std::string Triple = llvm::sys::getDefaultTargetTriple();
  clang::driver::Driver TheDriver(DriverProg, Triple, *Diags);
  TheDriver.setCheckInputsExist(false);
  if (!ResourceDir.empty()) {
    llvm::SmallString<256> Installed(ResourceDir);
    llvm::sys::path::remove_filename(Installed);
    llvm::sys::path::remove_filename(Installed);
    llvm::sys::path::remove_filename(Installed);
    if (llvm::sys::fs::exists(Installed)) {
      TheDriver.setInstalledDir(Installed.str());
    }
  }

  std::unique_ptr<clang::driver::Compilation> C(TheDriver.BuildCompilation(Argv));
  if (!C) {
    return nullptr;
  }

  const clang::driver::Command *CC1Cmd = nullptr;
  for (const auto &J : C->getJobs()) {
    auto *Cmd = llvm::dyn_cast<clang::driver::Command>(&J);
    if (!Cmd) {
      continue;
    }
    for (auto *A : Cmd->getArguments()) {
      if (std::string(A) == "-cc1") {
        CC1Cmd = Cmd;
        break;
      }
    }
    if (CC1Cmd) {
      break;
    }
  }
  if (!CC1Cmd) {
    llvm::errs() << "failed to find -cc1 job\n";
    return nullptr;
  }

  std::unique_ptr<CompilerInstance> CI(new CompilerInstance());
  CI->setDiagnostics(Diags.get());
  CompilerInvocation &Inv = CI->getInvocation();
  const auto &CCArgs = CC1Cmd->getArguments();
  CompilerInvocation::CreateFromArgs(Inv, CCArgs.begin(), CCArgs.end(), *Diags);

  CI->setTarget(TargetInfo::CreateTargetInfo(*Diags, Inv.TargetOpts));
  CI->createFileManager();
  CI->createSourceManager(CI->getFileManager());
  CI->createPreprocessor(TU_Complete);
  CI->createASTContext();
  return CI;
}

static bool buildTU(TU &T, const std::string &Path,
                    const std::vector<std::string> &DriverArgs) {
  std::vector<std::string> Args = DriverArgs;
  Args.push_back(Path);

  T.CI = makeCI_withDriver(Args);
  if (!T.CI) {
    return false;
  }

  auto &FEOpts = T.CI->getFrontendOpts();
  if (FEOpts.Inputs.empty()) {
    return false;
  }

  if (!T.CI->InitializeSourceManager(FEOpts.Inputs[0])) {
    return false;
  }

  SourceManager &SM = T.CI->getSourceManager();
  FileID MF = SM.getMainFileID();
  T.FE = SM.getFileEntryForID(MF);

  return T.FE != nullptr;
}

static void parseTU(TU &T) {
  class NullConsumer : public clang::ASTConsumer {};
  NullConsumer consumer;

  clang::InitializePreprocessor(
      T.CI->getPreprocessor(), T.CI->getPreprocessorOpts(),
      T.CI->getPCHContainerReader(), T.CI->getFrontendOpts());

  T.CI->getDiagnosticClient().BeginSourceFile(T.CI->getLangOpts(), &T.CI->getPreprocessor());
  clang::Preprocessor &PP = T.CI->getPreprocessor();
  PP.getBuiltinInfo().initializeBuiltins(PP.getIdentifierTable(), T.CI->getLangOpts());
  ParseAST(T.CI->getPreprocessor(), &consumer, T.CI->getASTContext(), false, clang::TU_Complete, nullptr);
  T.CI->getDiagnosticClient().EndSourceFile();
}

// ===== helpers =====
static std::pair<SourceLocation, SourceLocation>
BodyRange(CompilerInstance &CI, const FunctionDecl *FD) {
  SourceManager &SM = CI.getSourceManager();
  LangOptions &LO = CI.getLangOpts();
  const Stmt *Body = FD->getBody();
  SourceLocation B = SM.getFileLoc(Body->getSourceRange().getBegin());
  SourceLocation E = Lexer::getLocForEndOfToken(SM.getFileLoc(Body->getSourceRange().getEnd()), 0, SM, LO);
  return std::make_pair(B, E);
}

static bool LexRange(CompilerInstance &CI, const FileEntry *FE,
                     SourceLocation RB, SourceLocation RE,
                     std::vector<Tok> &Out) {
  std::vector<Tok> all;
  if (!LexFile(CI, FE, all)) {
    return false;
  }

  SourceManager &SM = CI.getSourceManager();
  RB = SM.getFileLoc(RB);
  RE = SM.getFileLoc(RE);

  for (const Tok &t : all) {
    SourceLocation L = SM.getFileLoc(t.Loc);
    if (!SM.isWrittenInSameFile(L, RB)) {
      continue;
    }
    if (!SM.isBeforeInTranslationUnit(L, RB) && SM.isBeforeInTranslationUnit(L, RE)) {
      Out.push_back(t);
    }
  }

  return true;
}

static FunctionDecl *FindFunctionByNameInMainFile(CompilerInstance &CI,
                                                  StringRef Name) {
  SourceManager &SM = CI.getSourceManager();
  FileID MF = SM.getMainFileID();
  TranslationUnitDecl *TUDecl = CI.getASTContext().getTranslationUnitDecl();

  for (auto it = TUDecl->decls_begin(), ie = TUDecl->decls_end(); it != ie; ++it) {
    auto *FD = llvm::dyn_cast<FunctionDecl>(*it);
    if (!FD || !FD->doesThisDeclarationHaveABody()) {
      continue;
    }
    if (FD->getNameAsString() != Name.str()) {
      continue;
    }

    SourceLocation Loc = SM.getFileLoc(FD->getLocation());
    if (!SM.isWrittenInSameFile(Loc, SM.getLocForStartOfFile(MF))) {
      continue;
    }

    return FD;
  }

  return nullptr;
}

static std::string GetText(CompilerInstance &CI, SourceRange SR) {
  SourceManager &SM = CI.getSourceManager();
  LangOptions &LO = CI.getLangOpts();
  return Lexer::getSourceText(CharSourceRange::getTokenRange(SR), SM, LO).str();
}

static SourceLocation StmtEndLoc(CompilerInstance &CI, Stmt *S) {
  SourceManager &SM = CI.getSourceManager();
  LangOptions &LO = CI.getLangOpts();
  return Lexer::getLocForEndOfToken(SM.getFileLoc(S->getSourceRange().getEnd()), 0, SM, LO);
}

static unsigned LineNo(CompilerInstance &CI, SourceLocation L) {
  FullSourceLoc FL = CI.getASTContext().getFullLoc(L);
  return FL.isValid() ? FL.getLineNumber() : 0;
}

static SourceLocation StartOfLine(CompilerInstance &CI, SourceLocation L) {
  SourceManager &SM = CI.getSourceManager();
  L = SM.getFileLoc(L);
  FileID FID = SM.getFileID(L);
  unsigned line = SM.getSpellingLineNumber(L);
  return SM.translateLineCol(FID, line, 1);
}

static void InsertAboveCtrlRaw(Rewriter &R, CompilerInstance &CI,
                               SourceLocation KeywordLoc,
                               const std::string &stmtOneLine) {
  if (stmtOneLine.empty()) {
    return;
  }
  SourceLocation lineStart = StartOfLine(CI, KeywordLoc);
  R.InsertTextBefore(lineStart, stmtOneLine + "\n");
}

static std::string BuildCallList(const std::set<std::string> &Vars) {
  std::string s;
  auto append = [&](const std::string &piece) {
    if (!s.empty()) {
      s += ", ";
    }
    s += piece;
  };

  if (!OptBase.empty()) {
    append("klee_track(" + OptBase + ",\"" + OptBase + "\")");
  }
  for (const auto &v : Vars) {
    append("klee_is_symbolic(" + v + ") ? (void)0 : klee_make_symbolic(&(" + v + "), sizeof(" + v + "), \"" + v + "\")");
  }
  return s;
}

// ===== record changed controls =====
enum CtrlKind { CK_For, CK_If, CK_While };
struct ChangedCtrl {
  CtrlKind kind;
  SourceLocation kwLocB;
  std::string condText;
  std::set<std::string> vars;
  bool forced;
};

static int FindExactTokenIndex(const std::vector<Tok> &Toks,
                               CompilerInstance &CI, SourceLocation KWLoc,
                               tok::TokenKind wantKind) {
  SourceManager &SM = CI.getSourceManager();
  unsigned want = SM.getFileOffset(SM.getFileLoc(KWLoc));
  for (int i = 0; i < (int)Toks.size(); ++i) {
    if (Toks[i].Kind != wantKind) {
      continue;
    }
    if (SM.getFileOffset(SM.getFileLoc(Toks[i].Loc)) == want) {
      return i;
    }
  }
  return -1;
}

static int MapBtoAExact(const std::vector<std::pair<int, int>> &eq, int bIdx) {
  for (const auto &p : eq) {
    if (p.second == bIdx) {
      return p.first;
    }
  }
  return -1;
}

static int MapAtoBExact(const std::vector<std::pair<int, int>> &eq, int aIdx) {
  for (const auto &p : eq) {
    if (p.first == aIdx) {
      return p.second;
    }
  }
  return -1;
}

// === top decls once
static void InsertTopDeclsOnce(Rewriter &R, CompilerInstance &CI,
                               const FunctionDecl *FD,
                               const std::set<std::string> &allVars) {
  std::string decls = BuildKvTopDecls(allVars);
  if (decls.empty()) {
    return;
  }

  SourceManager &SM = CI.getSourceManager();
  LangOptions &LO = CI.getLangOpts();
  const Stmt *Body = FD->getBody();
  SourceLocation where;

  if (const auto *CS = llvm::dyn_cast<CompoundStmt>(Body)) {
    SourceLocation LBrace = SM.getFileLoc(CS->getLBracLoc());
    where = Lexer::getLocForEndOfToken(LBrace, 0, SM, LO);
  } else {
    where = SM.getFileLoc(Body->getSourceRange().getBegin());
  }

  R.InsertText(where, "\n" + decls, true, true);
}

// === for-init rewrite (assign+calls; no decl)
static bool RewriteForInitAt(Rewriter &R, CompilerInstance &CI, ForStmt *FS,
                             const std::set<std::string> &vars) {
  if (vars.empty() && OptBase.empty()) {
    return false;
  }

  Stmt *Init = FS->getInit();
  SourceManager &SM = CI.getSourceManager();
  LangOptions &LO = CI.getLangOpts();

  if (!Init) {
    std::string assigns = BuildKvAssigns(vars);
    if (!assigns.empty()) {
      InsertAboveCtrlRaw(R, CI, FS->getForLoc(), assigns);
      unsigned off = SM.getFileOffset(StartOfLine(CI, FS->getForLoc()));
      gAssignOffB.push_back(off);
    }

    std::string calls = BuildCallsComma(vars);
    if (!calls.empty()) {
      SourceLocation afterLParen = Lexer::getLocForEndOfToken(FS->getLParenLoc(), 0, SM, LO);
      R.InsertText(afterLParen, calls, true, true);
      return true;
    }

    return !assigns.empty();
  }

  if (auto *E = dyn_cast<Expr>(Init)) {
    std::string assigns = BuildKvAssigns(vars);
    if (!assigns.empty()) {
      InsertAboveCtrlRaw(R, CI, FS->getForLoc(), assigns);
      unsigned off = SM.getFileOffset(StartOfLine(CI, FS->getForLoc()));
      gAssignOffB.push_back(off);
    }

    std::string calls = BuildCallsComma(vars);
    if (!calls.empty()) {
      std::string initText = GetText(CI, E->getSourceRange());
      std::string newInit = initText + ", " + calls;
      R.ReplaceText(E->getSourceRange(), newInit);
      return true;
    }

    return !assigns.empty();
  }

  if (auto *DS = dyn_cast<DeclStmt>(Init)) {
    if (!DS->isSingleDecl()) {
      return false;
    }

    auto *VD = dyn_cast<VarDecl>(DS->getSingleDecl());
    if (!VD) {
      return false;
    }
    if (!VD->hasInit()) {
      return false;
    }

    PrintingPolicy PP(CI.getLangOpts());
    std::string ty = VD->getType().getAsString(PP),
                name = VD->getNameAsString();
    std::string initExpr = GetText(CI, VD->getInit()->getSourceRange());
    std::string prologue = ty + " " + name + " = " + initExpr + ";\n" + BuildKvAssigns(vars);

    if (!prologue.empty()) {
      InsertAboveCtrlRaw(R, CI, FS->getForLoc(), prologue);
      unsigned off = SM.getFileOffset(StartOfLine(CI, FS->getForLoc()));
      gAssignOffB.push_back(off);
    }

    std::string calls = BuildCallsComma(vars);
    std::string assign = name + " = " + initExpr;
    std::string newInit = calls.empty() ? assign : (assign + ", " + calls);
    R.ReplaceText(DS->getSourceRange(), newInit);
    return true;
  }

  return false;
}

// === var collectors ===
static void CollectVarNamesFromExpr(Expr *E, std::set<std::string> &Out) {
  if (!E) {
    return;
  }

  E = E->IgnoreParenImpCasts();

  if (auto *ME = llvm::dyn_cast<MemberExpr>(E)) {
    llvm::SmallVector<std::pair<std::string, bool>, 8> comps;
    Expr *cur = ME;

    while (auto *M = llvm::dyn_cast<MemberExpr>(cur->IgnoreParenImpCasts())) {
      comps.emplace_back(M->getMemberNameInfo().getAsString(), M->isArrow());
      cur = M->getBase();
    }

    std::string base;
    if (auto *DRE = llvm::dyn_cast<DeclRefExpr>(cur->IgnoreParenImpCasts())) {
      if (auto *VD = llvm::dyn_cast_or_null<VarDecl>(DRE->getDecl()))
        base = VD->getNameAsString();
    } else if (llvm::isa<CXXThisExpr>(cur->IgnoreParenImpCasts()))
      base = "this";

    if (!base.empty()) {
      std::string path = base;
      for (int i = (int)comps.size() - 1; i >= 0; --i) {
        path += (comps[i].second ? "->" : ".");
        path += comps[i].first;
      }
      Out.insert(std::move(path));
    }
    return;
  }

  if (auto *ASE = llvm::dyn_cast<ArraySubscriptExpr>(E)) {
    std::string arrayAccess;
    llvm::raw_string_ostream OS(arrayAccess);
    LangOptions LO;
    E->printPretty(OS, nullptr, PrintingPolicy(LO));
    OS.flush();

    if (!arrayAccess.empty()) {
      Out.insert(arrayAccess);
    }
    return;
  }

  if (auto *DRE = llvm::dyn_cast<DeclRefExpr>(E)) {
    if (auto *VD = llvm::dyn_cast_or_null<VarDecl>(DRE->getDecl())) {
      Out.insert(VD->getNameAsString());
    }
    return;
  }

  for (Stmt *Ch : E->children()) {
    if (auto *CE = llvm::dyn_cast_or_null<Expr>(Ch)) {
      CollectVarNamesFromExpr(CE, Out);
    }
  }
}

class CFCVarCollector : public RecursiveASTVisitor<CFCVarCollector> {
public:
  explicit CFCVarCollector(CompilerInstance &CI, std::set<std::string> &Out)
      : CI(CI), Out(Out) {
  }

  bool VisitCallExpr(CallExpr *CE) {
    const FunctionDecl *FD = CE->getDirectCallee();
    if (!FD) {
      return true;
    }
    if (FD->getNameAsString() != "klee_assume_c") {
      return true;
    }

    for (unsigned i = 0; i < CE->getNumArgs(); ++i) {
      std::set<std::string> tmp;
      CollectVarNamesFromExpr(CE->getArg(i), tmp);
      for (auto &v : tmp) {
        Out.insert(v);
      }
    }
    return true;
  }

private:
  CompilerInstance &CI;
  std::set<std::string> &Out;
};

static void FilterOutLowfat(std::set<std::string> &S) {
  std::vector<std::string> drop;
  for (auto &v : S) {
    if (v.size() >= 6 && std::equal(v.begin(), v.begin() + 6, "LOWFAT")) {
      drop.push_back(v);
    }
  }
  for (auto &d : drop) {
    S.erase(d);
  }
}

class AssumeOffsetCollector : public RecursiveASTVisitor<AssumeOffsetCollector> {
public:
  CompilerInstance &CI;
  std::vector<unsigned> &Out;
  AssumeOffsetCollector(CompilerInstance &C, std::vector<unsigned> &O) : CI(C), Out(O) {}

  bool VisitCallExpr(CallExpr *CE) {
    const FunctionDecl *FD = CE->getDirectCallee();
    
    if (!FD) {
      return true;
    }
    if (FD->getNameAsString() != "klee_assume_c") {
      return true;
    }

    SourceManager &SM = CI.getSourceManager();
    SourceLocation L = SM.getFileLoc(CE->getExprLoc());
    Out.push_back(SM.getFileOffset(L));
    return true;
  }
};

class PatchedVisitor : public RecursiveASTVisitor<PatchedVisitor> {
  Rewriter &R;
  CompilerInstance &CI;
  const std::vector<Range> &Rs;
  std::set<unsigned> Anchors;
  const std::set<std::string> *CFCVars;
  const std::vector<Tok> &AToks;
  const std::vector<Tok> &BToks;
  const std::vector<std::pair<int, int>> &Eq;

public:
  std::vector<ChangedCtrl> Out;
  PatchedVisitor(Rewriter &RW, CompilerInstance &C,
                 const std::vector<Range> &Ranges,
                 const std::set<std::string> *CFCVarsPtr,
                 const std::vector<Tok> &AToksRef,
                 const std::vector<Tok> &BToksRef,
                 const std::vector<std::pair<int, int>> &EqRef)
      : R(RW), CI(C), Rs(Ranges), CFCVars(CFCVarsPtr), AToks(AToksRef),
        BToks(BToksRef), Eq(EqRef) {
  }

  bool VisitIfStmt(IfStmt *S) {
    return handleBranch(CK_If, S->getIfLoc(), S->getCond(), S);
  }

  bool VisitWhileStmt(WhileStmt *S) {
    return handleBranch(CK_While, S->getWhileLoc(), S->getCond(), S);
  }

  bool VisitForStmt(ForStmt *S) {
    return handleFor(S);
  }

private:
  bool condIntersects(Expr *E) {
    if (!E) {
      return false;
    }

    SourceManager &SM = CI.getSourceManager();
    LangOptions &LO = CI.getLangOpts();
    SourceRange SR = E->getSourceRange();
    SourceLocation CB = SM.getFileLoc(SR.getBegin());
    SourceLocation CE = Lexer::getLocForEndOfToken(SM.getFileLoc(SR.getEnd()), 0, SM, LO);
    
    for (const auto &Rng : Rs) {
      bool disjoint = SM.isBeforeInTranslationUnit(CE, Rng.B) ||
                      SM.isBeforeInTranslationUnit(Rng.E, CB);
      if (!disjoint) {
        return true;
      }
    }
    return false;
  }

  bool isCondChanged(Expr *Cond) {
    int bS, bE;
    if (!TokenSpanInBForRange(CI, BToks, Cond->getSourceRange(), bS, bE)) {
      return false;
    }
    // return CondTextChanged_ByContigMatch(AToks, BToks, bS, bE);
    return CondTextChanged_ByContigMatch(AToks, BToks, bS, bE, &Eq);
  }

  static std::set<std::string> Union(const std::set<std::string> &a,
                                     const std::set<std::string> &b) {
    std::set<std::string> r = a;
    r.insert(b.begin(), b.end());
    return r;
  }

  bool handleBranch(CtrlKind K, SourceLocation KWLoc, Expr *Cond, Stmt *) {
    if (!Cond) {
      return true;
    }
    if (!condIntersects(Cond)) {
      return true;
    }
    if (!isCondChanged(Cond)) {
      return true;
    }

    std::set<std::string> condVars;
    CollectVarNamesFromExpr(Cond, condVars);
    std::set<std::string> merged = CFCVars ? Union(condVars, *CFCVars) : condVars;

    std::string assigns = BuildKvAssigns(merged);
    std::string calls = BuildCallsStmt(merged);
    // HERE??
    // std::string toInsert = assigns + calls;
    std::string toInsert = calls + assigns;

    if (!toInsert.empty()) {
      SourceManager &SM = CI.getSourceManager();
      SourceLocation fileKW = SM.getFileLoc(KWLoc);
      unsigned off = SM.getFileOffset(StartOfLine(CI, fileKW));
      if (!Anchors.count(off)) {
        InsertAboveCtrlRaw(R, CI, fileKW, toInsert);
        Anchors.insert(off);
        gAssignOffB.push_back(off);
      }
    }

    std::string condText = GetText(CI, Cond->getSourceRange());
    Out.push_back(ChangedCtrl{K, KWLoc, condText, merged, false});
    return true;
  }

  bool handleFor(ForStmt *S) {
    Expr *Cond = S->getCond();
    if (!Cond) {
      return true;
    }
    if (!condIntersects(Cond)) {
      return true;
    }
    if (!isCondChanged(Cond)) {
      return true;
    }

    std::set<std::string> condVars;
    CollectVarNamesFromExpr(Cond, condVars);
    std::set<std::string> merged = CFCVars ? Union(condVars, *CFCVars) : condVars;

    (void) RewriteForInitAt(R, CI, S, merged);
    SourceManager &SM = CI.getSourceManager();
    unsigned off = SM.getFileOffset(StartOfLine(CI, S->getForLoc()));
    gAssignOffB.push_back(off);

    std::string condText = GetText(CI, Cond->getSourceRange());
    Out.push_back(ChangedCtrl{CK_For, S->getForLoc(), condText, merged, false});
    return true;
  }
};

// === map utils & assume arg rewrite ===
static SourceLocation MainFileLineStart(CompilerInstance &CI, unsigned line) {
  SourceManager &SM = CI.getSourceManager();
  FileID MF = SM.getMainFileID();
  return SM.translateLineCol(MF, line, 1);
}

static FunctionDecl *FindFunctionContainingLine(CompilerInstance &CI,
                                                unsigned line) {
  SourceManager &SM = CI.getSourceManager();
  FileID MF = SM.getMainFileID();
  TranslationUnitDecl *TUDecl = CI.getASTContext().getTranslationUnitDecl();

  for (auto it = TUDecl->decls_begin(), ie = TUDecl->decls_end(); it != ie; ++it) {
    auto *FD = llvm::dyn_cast<FunctionDecl>(*it);
    if (!FD || !FD->doesThisDeclarationHaveABody()) {
      continue;
    }

    SourceLocation Loc = SM.getFileLoc(FD->getLocation());
    if (!SM.isWrittenInSameFile(Loc, SM.getLocForStartOfFile(MF))) {
      continue;
    }

    unsigned s = LineNo(CI, FD->getSourceRange().getBegin());
    unsigned e = LineNo(CI, StmtEndLoc(CI, FD->getBody()));
    if (s && e && s <= line && line <= e) {
      return FD;
    }
  }

  return nullptr;
}

class StmtAtLineVisitor : public RecursiveASTVisitor<StmtAtLineVisitor> {
  CompilerInstance &CI;
  unsigned TargetLine;

public:
  Stmt *FoundStmt = nullptr;

  StmtAtLineVisitor(CompilerInstance &ci, unsigned line)
      : CI(ci), TargetLine(line) {
  }

  bool VisitStmt(Stmt *S) {
    if (!S) {
      return true;
    }
    SourceManager &SM = CI.getSourceManager();
    SourceLocation Loc = SM.getFileLoc(S->getLocStart());
    unsigned stmtLine = LineNo(CI, Loc);

    if (stmtLine == TargetLine) {
      if (llvm::isa<WhileStmt>(S) || llvm::isa<IfStmt>(S) || llvm::isa<ForStmt>(S)) {
        FoundStmt = S;
        return false; // Stop traversal
      }
      if (!FoundStmt) {
        FoundStmt = S;
      }
    }
    return true;
  }
};

static Stmt *FindStmtAtLine(CompilerInstance &CI, FunctionDecl *FD,
                            unsigned line) {
  if (!FD || !FD->doesThisDeclarationHaveABody()) {
    return nullptr;
  }

  StmtAtLineVisitor visitor(CI, line);
  visitor.TraverseStmt(FD->getBody());
  return visitor.FoundStmt;
}

static int FirstTokenAtOrAfter(CompilerInstance &CI,
                               const std::vector<Tok> &Toks, SourceLocation L) {
  SourceManager &SM = CI.getSourceManager();
  unsigned wantOff = SM.getFileOffset(SM.getFileLoc(L));

  for (int i = 0; i < (int)Toks.size(); ++i) {
    unsigned off = SM.getFileOffset(SM.getFileLoc(Toks[i].Loc));
    if (off >= wantOff) {
      return i;
    }
  }
  return (int)Toks.size();
}

static SourceLocation
MapAInsertToBLoc(CompilerInstance &A_CI, CompilerInstance &B_CI,
                 const std::vector<Tok> &AToks, const std::vector<Tok> &BToks,
                 const std::vector<std::pair<int, int>> &eq, int aInsIdx,
                 SourceLocation B_bodyBegin, SourceLocation) {
  int next_b = -1, prev_b = -1;

  for (const auto &p : eq) {
    if (p.first >= aInsIdx) {
      if (next_b < 0 || p.second < next_b) {
        next_b = p.second;
      }
    }
    if (p.first < aInsIdx) {
      if (prev_b < 0 || p.second > prev_b) {
        prev_b = p.second;
      }
    }
  }

  SourceManager &SMB = B_CI.getSourceManager();
  LangOptions &LOB = B_CI.getLangOpts();

  if (next_b >= 0) {
    return SMB.getFileLoc(BToks[next_b].Loc);
  }

  if (prev_b >= 0) {
    SourceLocation last = SMB.getFileLoc(BToks[prev_b].Loc);
    return Lexer::getLocForEndOfToken(last, 0, SMB, LOB);
  }

  return SMB.getFileLoc(B_bodyBegin);
}

static SourceLocation
MapAInsertToBLoc_CFC(CompilerInstance &A_CI, CompilerInstance &B_CI,
                     const std::vector<Tok> &AToks,
                     const std::vector<Tok> &BToks,
                     const std::vector<std::pair<int, int>> &eq, int aInsIdx,
                     SourceLocation B_bodyBegin, SourceLocation) {

  // Configuration parameters
  const int CONTEXT_WINDOW = 30;       // Number of tokens to check after insertion point
  const int STRICT_PREFIX = 2;         // First N tokens must match exactly
  const double MIN_MATCH_RATIO = 0.75; // Minimum 75% overall match required

  int next_b = -1, prev_b = -1;
  int best_context_score = 0;
  double best_match_ratio = 0.0;

  llvm::errs() << "[CFC_DIRECT] Insertion point in A: token index " << aInsIdx << "\n";

  if (aInsIdx < (int)AToks.size()) {
    llvm::errs() << "[CFC_DIRECT] First token at insertion: '"
                 << AToks[aInsIdx].Spelling << "'\n";
    llvm::errs() << "[CFC_DIRECT] First token at insertion: '"
                 << AToks[aInsIdx + 1].Spelling << "'\n";
    llvm::errs() << "[CFC_DIRECT] First token at insertion: '"
                 << AToks[aInsIdx + 2].Spelling << "'\n";
    llvm::errs() << "[CFC_DIRECT] First token at insertion: '"
                 << AToks[aInsIdx + 3].Spelling << "'\n";
    llvm::errs() << "[CFC_DIRECT] First token at insertion: '"
                 << AToks[aInsIdx + 4].Spelling << "'\n";
    llvm::errs() << "[CFC_DIRECT] First token at insertion: '"
                 << AToks[aInsIdx + 5].Spelling << "'\n";
    llvm::errs() << "[CFC_DIRECT] First token at insertion: '"
                 << AToks[aInsIdx + 6].Spelling << "'\n";
    llvm::errs() << "[CFC_DIRECT] First token at insertion: '"
                 << AToks[aInsIdx + 7].Spelling << "'\n";
    llvm::errs() << "[CFC_DIRECT] First token at insertion: '"
                 << AToks[aInsIdx + 8].Spelling << "'\n";
    llvm::errs() << "[CFC_DIRECT] First token at insertion: '"
                 << AToks[aInsIdx + 9].Spelling << "'\n";
  }

  // Track last match before insertion point for fallback
  for (const auto &p : eq) {
    if (p.first < aInsIdx) {
      if (prev_b < 0 || p.second > prev_b) {
        prev_b = p.second;
      }
    }
  }

  // Search all possible positions in B by directly comparing token text
  // Start from the beginning of BToks and look for matching sequences
  for (int b_candidate = 0; b_candidate < (int)BToks.size(); ++b_candidate) {

    // First, check if the STRICT_PREFIX tokens match exactly
    bool prefix_matches = true;
    int prefix_checked = 0;

    for (int i = 0; i < STRICT_PREFIX; ++i) {
      int a_pos = aInsIdx + i;
      int b_pos = b_candidate + i;

      if (a_pos >= (int)AToks.size() || b_pos >= (int)BToks.size()) {
        prefix_matches = false;
        break;
      }

      prefix_checked++;
      if (AToks[a_pos].Spelling != BToks[b_pos].Spelling) {
        prefix_matches = false;
        break;
      }
    }

    // If prefix doesn't match, skip this candidate
    if (!prefix_matches || prefix_checked < STRICT_PREFIX) {
      continue;
    }

    llvm::errs() << "[CFC_DIRECT] Candidate B[" << b_candidate
                 << "] passes strict prefix check\n";

    // Now check the full context window with FLEXIBLE matching
    // Allow gaps (inserted/deleted tokens) but maintain order
    int context_matches = 0;
    int tokens_checked = 0;
    int b_search_pos = b_candidate + STRICT_PREFIX; // Start after prefix
    const int MAX_SEARCH_AHEAD = 10; // Maximum gap to search for next match

    for (int offset = STRICT_PREFIX; offset < CONTEXT_WINDOW; ++offset) {
      int a_pos = aInsIdx + offset;

      if (a_pos >= (int)AToks.size()) {
        break;
      }

      tokens_checked++;

      // Search for this token in B within a limited window (allow gaps)
      bool found = false;
      for (int gap = 0; gap < MAX_SEARCH_AHEAD && (b_search_pos + gap) < (int)BToks.size(); ++gap) {
        if (AToks[a_pos].Spelling == BToks[b_search_pos + gap].Spelling) {
          context_matches++;
          b_search_pos = b_search_pos + gap + 1; // Move search position past this match
          found = true;
          break;
        }
      }

      // If not found within window, advance search position slightly
      if (!found) {
        b_search_pos++;
      }
    }

    // Calculate match ratio
    double match_ratio = (tokens_checked > 0) ? (double)context_matches / tokens_checked : 0.0;

    llvm::errs() << "[CFC_DIRECT] Candidate B[" << b_candidate
                 << "]: " << context_matches << "/" << tokens_checked
                 << " tokens match (" << (match_ratio * 100) << "%)\n";

    // Select this candidate if it meets threshold and is better than previous
    if (match_ratio >= MIN_MATCH_RATIO && context_matches > best_context_score) {
      next_b = b_candidate;
      best_context_score = context_matches;
      best_match_ratio = match_ratio;

      llvm::errs() << "[CFC_DIRECT] New best candidate: B[" << b_candidate
                   << "]\n";

      // If we found a perfect or near-perfect match, stop searching
      if (match_ratio >= 0.95 && context_matches >= CONTEXT_WINDOW - 2) {
        llvm::errs() << "[CFC_DIRECT] Found excellent match, stopping search\n";
        break;
      }
    }
  }

  SourceManager &SMB = B_CI.getSourceManager();
  LangOptions &LOB = B_CI.getLangOpts();

  // Use the best candidate found
  if (next_b >= 0) {
    llvm::errs() << "[CFC_DIRECT] Selected B[" << next_b << "] with "
                 << best_context_score << " matches ("
                 << (best_match_ratio * 100) << "%)\n";

    SourceLocation tokLoc = SMB.getFileLoc(BToks[next_b].Loc);
    unsigned lineNum = SMB.getSpellingLineNumber(tokLoc);
    llvm::errs() << "[CFC_DIRECT] Inserting at line " << lineNum << "\n";
    
    return StartOfLine(B_CI, tokLoc);
  }

  // Fallback 1: Insert after the last match before insertion point
  if (prev_b >= 0) {
    llvm::errs()
        << "[CFC_DIRECT] No good match found, using fallback (after prev match B["
        << prev_b << "])\n";

    SourceLocation last = SMB.getFileLoc(BToks[prev_b].Loc);
    unsigned lineNum = SMB.getSpellingLineNumber(last);
    llvm::errs() << "[CFC_DIRECT] Fallback insertion after line " << lineNum << "\n";

    return Lexer::getLocForEndOfToken(last, 0, SMB, LOB);
  }

  // Fallback 2: Insert at function body begin
  llvm::errs() << "[CFC_DIRECT] No matches found, inserting at function body begin\n";
  return SMB.getFileLoc(B_bodyBegin);
}

static void InsertAt(Rewriter &R, SourceLocation Where,
                     const std::string &oneLineStmt) {
  if (oneLineStmt.empty()) {
    return;
  }
  R.InsertText(Where, oneLineStmt + "\n", true, true);
}

static SourceLocation
MapBInsertToALoc(CompilerInstance &A_CI, CompilerInstance &B_CI,
                 const std::vector<Tok> &AToks, const std::vector<Tok> &BToks,
                 const std::vector<std::pair<int, int>> &eq, int bIdx,
                 SourceLocation A_bodyBegin, SourceLocation) {
  int next_a = -1, prev_a = -1;

  for (const auto &p : eq) {
    if (p.second >= bIdx) {
      if (next_a < 0 || p.first < next_a) {
        next_a = p.first;
      }
    }
    if (p.second < bIdx) {
      if (prev_a < 0 || p.first > prev_a) {
        prev_a = p.first;
      }
    }
  }

  SourceManager &SMA = A_CI.getSourceManager();
  LangOptions &LOA = A_CI.getLangOpts();

  if (next_a >= 0) {
    SourceLocation tokA = SMA.getFileLoc(AToks[next_a].Loc);
    unsigned line = SMA.getSpellingLineNumber(tokA);
    FileID FID = SMA.getFileID(tokA);
    return SMA.translateLineCol(FID, line, 1);
  }

  if (prev_a >= 0) {
    SourceLocation last = SMA.getFileLoc(AToks[prev_a].Loc);
    return Lexer::getLocForEndOfToken(last, 0, SMA, LOA);
  }

  return SMA.getFileLoc(A_bodyBegin);
}

static std::string BuildMakeSymbolicLine() {
  // klee_make_symbolic(&<lowfat_var>, sizeof(<lowfat_var>), "<lowfat_var>");
  std::string result = "klee_make_symbolic(&" + OptLowfatVar + ", sizeof(" +
                       OptLowfatVar + "), \"" + OptLowfatVar + "\");";

  if (!OptRealVar.empty()) {
    result += " " + OptRealVar + " = " + OptLowfatVar + ";";
  }

  return result;
}

static std::string BuildAssumeLine(bool isPF) {
  if (isPF) {
    return "\nklee_assume_c(1); klee_assert(0);";
  }
  return "klee_assume_c(" + (OptAssume.empty() ? std::string("1") : OptAssume) + "); klee_assert(0);";
}

static Expr *FindMatchingSubExpr(CompilerInstance &CI, Expr *E,
                                 const std::string &targetText) {
  if (!E) {
    return nullptr;
  }

  std::string currentText = GetText(CI, E->getSourceRange());

  auto removeSpaces = [](std::string s) {
    s.erase(std::remove(s.begin(), s.end(), ' '), s.end());
    s.erase(std::remove(s.begin(), s.end(), '\t'), s.end());
    s.erase(std::remove(s.begin(), s.end(), '\n'), s.end());
    return s;
  };

  if (removeSpaces(currentText) == removeSpaces(targetText)) {
    return E;
  }

  for (Stmt *Ch : E->children()) {
    if (auto *ChildExpr = llvm::dyn_cast_or_null<Expr>(Ch)) {
      if (Expr *Found = FindMatchingSubExpr(CI, ChildExpr, targetText)) {
        return Found;
      }
    }
  }

  return nullptr;
}

// Returns true if the expression subtree references a variable named `base`.
// Used to locate which operand of a compound condition actually touches the
// crashing buffer (e.g. `sieve` in `i < size && sieve[++i] == 0`).
static bool ExprMentionsBase(Expr *E, const std::string &base) {
  if (!E) {
    return false;
  }
  E = E->IgnoreParenImpCasts();
  if (auto *DRE = llvm::dyn_cast<DeclRefExpr>(E)) {
    if (auto *VD = llvm::dyn_cast_or_null<VarDecl>(DRE->getDecl())) {
      if (VD->getNameAsString() == base) {
        return true;
      }
    }
  }
  for (Stmt *Ch : E->children()) {
    if (auto *CE = llvm::dyn_cast_or_null<Expr>(Ch)) {
      if (ExprMentionsBase(CE, base)) {
        return true;
      }
    }
  }
  return false;
}

// Walk down through the top-level logical operators (`&&` / `||`) of a
// condition and return the minimal operand subtree that touches `base`.
// The crash report only carries a line number, so the buffer name is what lets
// us pick the right operand. If both sides of a logical operator reference the
// buffer the choice is ambiguous, so we bail out (nullptr) and let the caller
// fall back to wrapping the whole condition.
static Expr *FindCrashOperandByBase(Expr *E, const std::string &base) {
  if (!E || base.empty()) {
    return nullptr;
  }
  Expr *S = E->IgnoreParenImpCasts();
  if (auto *BO = llvm::dyn_cast<BinaryOperator>(S)) {
    if (BO->isLogicalOp()) {
      bool inL = ExprMentionsBase(BO->getLHS(), base);
      bool inR = ExprMentionsBase(BO->getRHS(), base);
      if (inL && inR) {
        return nullptr; // ambiguous: both operands touch the buffer
      }
      if (inR) {
        return FindCrashOperandByBase(BO->getRHS(), base);
      }
      if (inL) {
        return FindCrashOperandByBase(BO->getLHS(), base);
      }
      return nullptr;
    }
  }
  // Non-logical node: it is the crashing operand iff it touches the buffer.
  return ExprMentionsBase(S, base) ? S : nullptr;
}

// Locate a WhileStmt in FD whose condition references `base`, preferring the one
// nearest `nearLine`. Used to recover the patched while when the token-level
// mapping lands off the while line (e.g. the patch relocated `++` out of the
// subscript), so the fuzzy context match drops below threshold.
class WhileByBaseVisitor : public RecursiveASTVisitor<WhileByBaseVisitor> {
public:
  WhileByBaseVisitor(CompilerInstance &ci, std::string base, unsigned nearLine)
      : CI(ci), Base(std::move(base)), NearLine(nearLine) {
  }

  bool VisitWhileStmt(WhileStmt *WS) {
    if (!WS || !WS->getCond()) {
      return true;
    }
    if (!ExprMentionsBase(WS->getCond(), Base)) {
      return true;
    }
    SourceManager &SM = CI.getSourceManager();
    unsigned line = LineNo(CI, SM.getFileLoc(WS->getLocStart()));
    unsigned dist = (line > NearLine) ? (line - NearLine) : (NearLine - line);
    if (!Found || dist < BestDist) {
      Found = WS;
      BestDist = dist;
    }
    return true;
  }

  WhileStmt *Found = nullptr;

private:
  CompilerInstance &CI;
  std::string Base;
  unsigned NearLine;
  unsigned BestDist = 0;
};

static WhileStmt *FindWhileStmtByBaseNear(CompilerInstance &CI, FunctionDecl *FD,
                                          const std::string &base,
                                          unsigned nearLine) {
  if (!FD || !FD->doesThisDeclarationHaveABody() || base.empty()) {
    return nullptr;
  }
  WhileByBaseVisitor V(CI, base, nearLine);
  V.TraverseStmt(FD->getBody());
  return V.Found;
}

static bool
WrapWhileConditionWithCfc(Rewriter &R, CompilerInstance &CI, WhileStmt *WS,
                          bool isPF, const std::string &originalCondText = "") {
  if (!WS) {
    return false;
  }

  Expr *Cond = WS->getCond();
  if (!Cond) {
    return false;
  }

  SourceManager &SM = CI.getSourceManager();

  Expr *TargetExpr = Cond;
  bool narrowed = false;

  // Preferred: use the crashing buffer name to pin the exact operand of the
  // condition. The crash report has no column, but it does carry the overflowed
  // buffer (passed via --base), which is enough to disambiguate
  // `i < size && sieve[++i] == 0` and wrap only the `sieve[++i] == 0` operand.
  if (!OptBase.empty()) {
    if (Expr *CrashOp = FindCrashOperandByBase(Cond, OptBase)) {
      TargetExpr = CrashOp;
      narrowed = true;
      llvm::errs() << "[CFC] Narrowed to crash operand by base '" << OptBase
                   << "'\n";
    } else {
      llvm::errs() << "[CFC] Could not narrow by base '" << OptBase
                   << "' (absent or ambiguous), using full condition\n";
    }
  }

  // Fallback for the patched side: match the original condition text.
  if (!narrowed && !originalCondText.empty()) {
    Expr *MatchingExpr = FindMatchingSubExpr(CI, Cond, originalCondText);
    if (MatchingExpr) {
      TargetExpr = MatchingExpr;
      llvm::errs()
          << "[CFC] Found matching subexpression in patched condition\n";
    } else {
      llvm::errs()
          << "[CFC] WARNING: Could not find matching subexpression, using full condition\n";
    }
  }

  SourceRange TargetRange = TargetExpr->getSourceRange();
  SourceLocation TargetBegin = SM.getFileLoc(TargetRange.getBegin());
  // Pass the *token range* end (the start of the last token) to ReplaceText.
  // Rewriter::ReplaceText treats the range as a token range and already extends
  // it by the length of the last token (Rewriter::getRangeSize). Advancing here
  // with getLocForEndOfToken would push the end onto the following token and
  // make ReplaceText swallow it -- e.g. the while's closing ')'.
  SourceLocation TargetEnd = SM.getFileLoc(TargetRange.getEnd());

  if (TargetBegin.isInvalid() || TargetEnd.isInvalid()) {
    return false;
  }

  std::string targetText = GetText(CI, TargetRange);

  std::string cfcExpr =
      isPF ? std::string("1")
           : (OptAssume.empty() ? std::string("1") : OptAssume);

  // Wrap the crashing operand with a GCC statement expression so the
  // assume/assert run in the operand's own short-circuit slot, immediately
  // before it is evaluated. The statement expression yields the value of its
  // last statement (the operand), so it can stand in place wherever the operand
  // appears (e.g. as the RHS of `&&`):
  //   ({klee_assume_c(<cfc>); klee_assert(0); <operand>;})
  std::string wrapped = "({klee_assume_c(" + cfcExpr + "); klee_assert(0); " +
                        targetText + ";})";

  R.ReplaceText(SourceRange(TargetBegin, TargetEnd), wrapped);

  return true;
}

class ForInitRewriterA : public RecursiveASTVisitor<ForInitRewriterA> {
  Rewriter &R;
  CompilerInstance &CI;
  std::map<unsigned, std::set<std::string>> &Targets;

public:
  ForInitRewriterA(Rewriter &RW, CompilerInstance &C,
                   std::map<unsigned, std::set<std::string>> &T)
      : R(RW), CI(C), Targets(T) {
  }

  bool VisitForStmt(ForStmt *S) {
    SourceManager &SM = CI.getSourceManager();
    unsigned off = SM.getFileOffset(SM.getFileLoc(S->getForLoc()));
    auto it = Targets.find(off);
    if (it == Targets.end()) {
      return true;
    }
    RewriteForInitAt(R, CI, S, it->second);
    gAssignOffA.push_back(SM.getFileOffset(StartOfLine(CI, S->getForLoc())));
    Targets.erase(it);
    return true;
  }
};

// === cond alias rewrite between assign and next assume ===
static bool CanonicalMemberPath(Expr *E, std::string &out) {
  E = E ? E->IgnoreParenImpCasts() : nullptr;
  if (!E) {
    return false;
  }

  const MemberExpr *Top = llvm::dyn_cast<MemberExpr>(E);
  if (!Top) {
    return false;
  }

  llvm::SmallVector<std::pair<std::string, bool>, 8> comps;
  const Expr *cur = Top;

  while (auto *M = llvm::dyn_cast<MemberExpr>(cur->IgnoreParenImpCasts())) {
    comps.emplace_back(M->getMemberNameInfo().getAsString(), M->isArrow());
    cur = M->getBase();
  }

  std::string base;
  if (auto *DRE = llvm::dyn_cast<DeclRefExpr>(cur->IgnoreParenImpCasts())) {
    if (auto *VD = llvm::dyn_cast_or_null<VarDecl>(DRE->getDecl())) {
      base = VD->getNameAsString();
    }
  } else if (llvm::isa<CXXThisExpr>(cur->IgnoreParenImpCasts())) {
    base = "this";
  }

  if (base.empty()) {
    return false;
  }

  std::string path = base;
  for (int i = (int)comps.size() - 1; i >= 0; --i) {
    path += (comps[i].second ? "->" : ".");
    path += comps[i].first;
  }

  out.swap(path);
  return true;
}

class CondAliasRewriter : public RecursiveASTVisitor<CondAliasRewriter> {
  Rewriter &R;
  CompilerInstance &CI;
  const std::unordered_map<std::string, std::string> &Alias;
  const std::vector<unsigned> &Assign, &Assume;

public:
  CondAliasRewriter(Rewriter &RW, CompilerInstance &C,
                    const std::unordered_map<std::string, std::string> &A,
                    const std::vector<unsigned> &Asn,
                    const std::vector<unsigned> &Asm)
      : R(RW), CI(C), Alias(A), Assign(Asn), Assume(Asm) {
  }

  bool VisitIfStmt(IfStmt *S) {
    if (!S || !S->getCond()) {
      return true;
    }

    SourceManager &SM = CI.getSourceManager();
    unsigned condOff = SM.getFileOffset(SM.getFileLoc(S->getCond()->getSourceRange().getBegin()));
    auto itA = std::upper_bound(Assign.begin(), Assign.end(), condOff);

    if (itA == Assign.begin()){
      return true;
    }

    --itA;
    unsigned aOff = *itA;
    auto itS = std::upper_bound(Assume.begin(), Assume.end(), aOff);
    
    if (itS == Assume.end()){
      return true;
    }
    if (condOff >= *itS) {
      return true;
    }
    rewriteCondExpr(S->getCond(), nullptr);
    return true;
  }

  void rewriteCondExpr(Expr *E, Expr *parent) {
    if (!E) {
      return;
    }

    E = E->IgnoreParenImpCasts();

    if (auto *ME = llvm::dyn_cast<MemberExpr>(E)) {
      if (!llvm::isa<MemberExpr>(parent)) {
        std::string canonical;
        if (CanonicalMemberPath(ME, canonical)) {
          auto it = Alias.find(canonical);
          if (it != Alias.end()) {
            R.ReplaceText(ME->getSourceRange(), it->second);
          }
        }
      }

      if (Expr *B = ME->getBase()) {
        rewriteCondExpr(B, E);
      }
      return;
    }

    for (Stmt *Ch : E->children()) {
      if (auto *CE = llvm::dyn_cast_or_null<Expr>(Ch)) {
        rewriteCondExpr(CE, E);
      }
    }
  }
};

struct __KvAssumeRewriter final : public RecursiveASTVisitor<__KvAssumeRewriter> {
  Rewriter &R;
  CompilerInstance &CI;
  explicit __KvAssumeRewriter(Rewriter &RW, CompilerInstance &C) : R(RW), CI(C) {}

  bool VisitCallExpr(CallExpr *CE) {
    const FunctionDecl *FD = CE->getDirectCallee();
    if (!FD) {
      return true;
    }
    if (FD->getNameAsString() != "klee_assume_c") {
      return true;
    }
    for (unsigned i = 0; i < CE->getNumArgs(); ++i) {
      rewriteArg(CE->getArg(i), nullptr);
    }
    return true;
  }

  void rewriteArg(Expr *E, Expr *parent) {
    if (!E) {
      return;
    }

    E = E->IgnoreParenImpCasts();

    if (auto *ME = llvm::dyn_cast<MemberExpr>(E)) {
      if (!llvm::isa<MemberExpr>(parent)) {
        std::string original = GetText(CI, ME->getSourceRange());
        if (!original.empty() && original.rfind("kvvak_", 0) != 0) {
          std::string alias = "kvvak_" + SafeName(original);
          R.ReplaceText(ME->getSourceRange(), alias);
        }
      }

      if (Expr *B = ME->getBase()) {
        rewriteArg(B, E);
      }
      return;
    }

    for (Stmt *Ch : E->children()) {
      if (auto *CE = llvm::dyn_cast_or_null<Expr>(Ch)) {
        rewriteArg(CE, E);
      }
    }
  }
};

struct AssumeRange {
  SourceLocation lineStart;
  SourceLocation endAfter;

  bool valid() const {
    return lineStart.isValid();
  }
};

static SourceLocation EndOfStmtWithSemi(CompilerInstance &CI, CallExpr *CE) {
  SourceManager &SM = CI.getSourceManager();
  LangOptions &LO = CI.getLangOpts();
  SourceLocation after =Lexer::findLocationAfterToken(CE->getLocEnd(), tok::semi, SM, LO, true);
  
  if (!after.isValid()) {
    after = Lexer::getLocForEndOfToken(CE->getLocEnd(), 0, SM, LO);
  }
  return SM.getFileLoc(after);
}

class __FirstAssumeFinder : public RecursiveASTVisitor<__FirstAssumeFinder> {
public:
  CompilerInstance &CI;
  AssumeRange AR;
  explicit __FirstAssumeFinder(CompilerInstance &C) : CI(C) {}

  bool VisitCallExpr(CallExpr *CE) {
    const FunctionDecl *FD = CE->getDirectCallee();
    if (!FD) {
      return true;
    }
    if (FD->getNameAsString() != "klee_assume_c") {
      return true;
    }
    SourceLocation startLine = StartOfLine(CI, CE->getLocStart()); // Clang 6
    SourceLocation endAfter = EndOfStmtWithSemi(CI, CE);

    if (!AR.valid()) {
      AR.lineStart = startLine;
      AR.endAfter = endAfter;
    } else {
      SourceManager &SM = CI.getSourceManager();
      if (SM.isBeforeInTranslationUnit(startLine, AR.lineStart)) {
        AR.lineStart = startLine;
        AR.endAfter = endAfter;
      }
    }
    return true;
  }
};

static AssumeRange FirstAssumeInFunc(CompilerInstance &CI, FunctionDecl *FD) {
  __FirstAssumeFinder F(CI);
  F.TraverseStmt(FD->getBody());
  return F.AR;
}

// ===== main =====
int main(int argc, const char **argv) {
  llvm::cl::opt<std::string> OrigPath(llvm::cl::Positional, llvm::cl::Required,
                                      llvm::cl::desc("<original.c>"));
  llvm::cl::opt<std::string> PatchPath(llvm::cl::Positional, llvm::cl::Required,
                                       llvm::cl::desc("<patched.c>"));
  llvm::cl::opt<std::string> ExtraArgs(
      "extra-args",
      llvm::cl::desc("space-separated extra compile args (quote), e.g. \"-I... "
                     "-D... -x c -std=c99\""),
      llvm::cl::init(""));

  llvm::cl::ParseCommandLineOptions(
      argc, argv,
      "Insert KLEE calls with three missions: symbolize, cfc, or ms_sym (Clang 6 / C99, "
      "C++11)\n");

  if (OptMission != "symbolize" && OptMission != "cfc" && OptMission != "ms_sym") {
    llvm::errs() << "--mission must be 'symbolize', 'cfc', or 'ms_sym'\n";
    return 1;
  }

  if (OptMission == "symbolize" && OptFuncName.empty()) {
    llvm::errs() << "symbolize mission requires --func-name\n";
    return 1;
  }

  if (OptMission == "cfc" && OptLoc <= 0) {
    llvm::errs() << "cfc mission requires --loc=N\n";
    return 1;
  }

  if (OptMission == "ms_sym" && OptLoc <= 0) {
    llvm::errs() << "ms_sym mission requires --loc=N\n";
    return 1;
  }

  if (OptMission == "ms_sym" && OptLowfatVar.empty()) {
    llvm::errs() << "ms_sym mission requires --lowfat-var\n";
    return 1;
  }

  std::vector<std::string> DriverArgs;
  DriverArgs.push_back("-x");
  DriverArgs.push_back("c");

  if (!ExtraArgs.empty()) {
    auto toks = SplitExtraArgs(ExtraArgs);
    DriverArgs.insert(DriverArgs.end(), toks.begin(), toks.end());
  }

  TU A, B;
  if (!buildTU(A, OrigPath, DriverArgs) || !buildTU(B, PatchPath, DriverArgs)) {
    llvm::errs() << "Failed to initialize translation units.\n";
    return 2;
  }

  parseTU(A);
  parseTU(B);

  if (OptMission == "cfc") {
    Rewriter RA, RB;
    RA.setSourceMgr(A.CI->getSourceManager(), A.CI->getLangOpts());
    RB.setSourceMgr(B.CI->getSourceManager(), B.CI->getLangOpts());

    SourceLocation A_lineLoc = MainFileLineStart(*A.CI, (unsigned)OptLoc);
    if (A_lineLoc.isInvalid()) {
      llvm::errs() << "cfc: invalid --loc in original.\n";
      return 8;
    }

    FunctionDecl *FD_A = FindFunctionContainingLine(*A.CI, (unsigned)OptLoc);
    if (!FD_A) {
      llvm::errs() << "cfc: no function contains --loc in original.\n";
      return 9;
    }
    std::string funcName = FD_A->getNameAsString();

    Stmt *StmtA = FindStmtAtLine(*A.CI, FD_A, (unsigned)OptLoc);
    WhileStmt *WhileA = StmtA ? llvm::dyn_cast<WhileStmt>(StmtA) : nullptr;

    std::string originalCondText;
    if (WhileA && WhileA->getCond()) {
      originalCondText = GetText(*A.CI, WhileA->getCond()->getSourceRange());
    }

    if (WhileA) {
      llvm::errs() << "[CFC] Detected WhileStmt at --loc, wrapping condition with statement expression\n";
      WrapWhileConditionWithCfc(RA, *A.CI, WhileA, false, "");
    } else {
      InsertAt(RA, A_lineLoc, BuildAssumeLine(false));
    }

    FunctionDecl *FD_B = FindFunctionByNameInMainFile(*B.CI, funcName);
    if (!FD_B) {
      llvm::errs() << "cfc: function '" << funcName << "' not found in patched.\n";
      return 10;
    }

    // Insert extern for LOWFAT variable if provided and valid
    if (!OptLowfatVar.empty()) {
      InsertLowfatExtern(RA, *A.CI, FD_A, OptLowfatVar);
      InsertLowfatExtern(RB, *B.CI, FD_B, OptLowfatVar);
    }

    auto AR = BodyRange(*A.CI, FD_A);
    SourceLocation AB = AR.first, AE = AR.second;

    auto BR = BodyRange(*B.CI, FD_B);
    SourceLocation BB = BR.first, BE = BR.second;

    std::vector<Tok> AToks, BToks;
    if (!LexRange(*A.CI, A.FE, AB, AE, AToks) || !LexRange(*B.CI, B.FE, BB, BE, BToks)) {
      llvm::errs() << "cfc: lexing function bodies failed.\n";
      return 11;
    }

    int aInsIdx = FirstTokenAtOrAfter(*A.CI, AToks, A_lineLoc);
    if (aInsIdx < 0) {
      aInsIdx = 0;
    }
    if (aInsIdx > (int)AToks.size()) {
      aInsIdx = (int)AToks.size();
    }

    std::vector<std::pair<int, int>> eq;
    (void)DiffTokens(AToks, BToks, &eq);
    SourceLocation B_where = MapAInsertToBLoc_CFC(*A.CI, *B.CI, AToks, BToks, eq, aInsIdx, BB, BE);

    if (WhileA) {
      unsigned bLine = LineNo(*B.CI, B_where);
      Stmt *StmtB = FindStmtAtLine(*B.CI, FD_B, bLine);
      WhileStmt *WhileB = StmtB ? llvm::dyn_cast<WhileStmt>(StmtB) : nullptr;

      // The token-level mapping can miss the while line when the patch moved
      // tokens around the condition (e.g. `sieve[++i]` -> `++i ... sieve[i]`),
      // dropping the context-match ratio below threshold so B_where lands before
      // the while. We already know the crash is in a while condition, so recover
      // by locating the patched while whose condition still touches the buffer.
      if (!WhileB && !OptBase.empty()) {
        WhileB = FindWhileStmtByBaseNear(*B.CI, FD_B, OptBase, bLine);
        if (WhileB) {
          llvm::errs() << "[CFC] Recovered patched WhileStmt by base '" << OptBase
                       << "' near line " << bLine << "\n";
        }
      }

      if (WhileB) {
        llvm::errs() << "[CFC] Detected WhileStmt in patched, wrapping condition\n";
        WrapWhileConditionWithCfc(RB, *B.CI, WhileB, true, originalCondText);
      } else {
        llvm::errs() << "[CFC] WARNING: Original was WhileStmt but patched is not\n";
        InsertAt(RB, B_where, BuildAssumeLine(true));
      }
    } else {
      InsertAt(RB, B_where, BuildAssumeLine(true));
    }

    {
      SourceManager &SM = A.CI->getSourceManager();
      if (const RewriteBuffer *Buf = RA.getRewriteBufferFor(SM.getMainFileID())) {
        std::error_code EC;
        llvm::raw_fd_ostream OS(OrigPath.getValue(), EC, SS_OPENFLAG);
        
        if (EC) {
          llvm::errs() << "write error (orig): " << EC.message() << "\n";
          return 15;
        }
        Buf->write(OS);
      }
    }
    {
      SourceManager &SM = B.CI->getSourceManager();
      if (const RewriteBuffer *Buf = RB.getRewriteBufferFor(SM.getMainFileID())) {
        std::error_code EC;
        llvm::raw_fd_ostream OS(PatchPath.getValue(), EC, SS_OPENFLAG);
        
        if (EC) {
          llvm::errs() << "write error (patch): " << EC.message() << "\n";
          return 16;
        }
        Buf->write(OS);
      }
    }
    return 0;
  } 
  else if (OptMission == "ms_sym") {
    Rewriter RA, RB;
    RA.setSourceMgr(A.CI->getSourceManager(), A.CI->getLangOpts());
    RB.setSourceMgr(B.CI->getSourceManager(), B.CI->getLangOpts());

    SourceLocation A_lineLoc = MainFileLineStart(*A.CI, (unsigned)OptLoc);
    if (A_lineLoc.isInvalid()) {
      llvm::errs() << "ms_sym: invalid --loc in original.\n";
      return 8;
    }

    FunctionDecl *FD_A = FindFunctionContainingLine(*A.CI, (unsigned)OptLoc);
    if (!FD_A) {
      llvm::errs() << "ms_sym: no function contains --loc in original.\n";
      return 9;
    }
    std::string funcName = FD_A->getNameAsString();

    std::string insertStr = BuildMakeSymbolicLine();
    InsertAt(RA, A_lineLoc, insertStr);

    FunctionDecl *FD_B = FindFunctionByNameInMainFile(*B.CI, funcName);
    if (!FD_B) {
      llvm::errs() << "ms_sym: function '" << funcName << "' not found in patched.\n";
      return 10;
    }

    auto AR = BodyRange(*A.CI, FD_A);
    SourceLocation AB = AR.first, AE = AR.second;

    auto BR = BodyRange(*B.CI, FD_B);
    SourceLocation BB = BR.first, BE = BR.second;

    std::vector<Tok> AToks, BToks;
    if (!LexRange(*A.CI, A.FE, AB, AE, AToks) || !LexRange(*B.CI, B.FE, BB, BE, BToks)) {
      llvm::errs() << "ms_sym: lexing function bodies failed.\n";
      return 11;
    }

    int aInsIdx = FirstTokenAtOrAfter(*A.CI, AToks, A_lineLoc);
    if (aInsIdx < 0) {
      aInsIdx = 0;
    }
    if (aInsIdx > (int)AToks.size()) {
      aInsIdx = (int)AToks.size();
    }

    std::vector<std::pair<int, int>> eq;
    (void)DiffTokens(AToks, BToks, &eq);
    SourceLocation B_where = MapAInsertToBLoc(*A.CI, *B.CI, AToks, BToks, eq, aInsIdx, BB, BE);

    InsertAt(RB, B_where, insertStr);

    {
      SourceManager &SM = A.CI->getSourceManager();
      if (const RewriteBuffer *Buf = RA.getRewriteBufferFor(SM.getMainFileID())) {
        std::error_code EC;
        llvm::raw_fd_ostream OS(OrigPath.getValue(), EC, SS_OPENFLAG);

        if (EC) {
          llvm::errs() << "write error (orig): " << EC.message() << "\n";
          return 15;
        }
        Buf->write(OS);
      }
    }
    {
      SourceManager &SM = B.CI->getSourceManager();
      if (const RewriteBuffer *Buf = RB.getRewriteBufferFor(SM.getMainFileID())) {
        std::error_code EC;
        llvm::raw_fd_ostream OS(PatchPath.getValue(), EC, SS_OPENFLAG);

        if (EC) {
          llvm::errs() << "write error (patch): " << EC.message() << "\n";
          return 16;
        }
        Buf->write(OS);
      }
    }
    return 0;
  } 
  else { // symbolize
    FunctionDecl *FD_B = FindFunctionByNameInMainFile(*B.CI, OptFuncName);
    if (!FD_B) {
      llvm::errs() << "Function '" << OptFuncName << "' not found in patched main file.\n";
      return 3;
    }

    FunctionDecl *FD_A = FindFunctionByNameInMainFile(*A.CI, OptFuncName);
    if (!FD_A) {
      llvm::errs() << "Function '" << OptFuncName << "' not found in original main file.\n";
      return 4;
    }

    Rewriter RA, RB;
    RA.setSourceMgr(A.CI->getSourceManager(), A.CI->getLangOpts());
    RB.setSourceMgr(B.CI->getSourceManager(), B.CI->getLangOpts());

    if (!OptLowfatVar.empty()) {
      InsertLowfatExtern(RA, *A.CI, FD_A, OptLowfatVar);
      InsertLowfatExtern(RB, *B.CI, FD_B, OptLowfatVar);
    }

    auto BR = BodyRange(*B.CI, FD_B);
    SourceLocation BB = BR.first, BE = BR.second;

    auto AR = BodyRange(*A.CI, FD_A);
    SourceLocation AB = AR.first, AE = AR.second;

    std::vector<Tok> AToks, BToks;
    if (!LexRange(*A.CI, A.FE, AB, AE, AToks) || !LexRange(*B.CI, B.FE, BB, BE, BToks)) {
      llvm::errs() << "Lexing function bodies failed.\n";
      return 5;
    }

    RemoveAssumeTokens(AToks);
    RemoveAssumeTokens(BToks);

    std::vector<std::pair<int, int>> eq;
    std::vector<Edit> edits = DiffTokens(AToks, BToks, &eq);
    std::vector<Range> ranges = ToMergedRanges(BToks, edits, B.CI->getSourceManager(), B.CI->getLangOpts());
    std::set<std::string> cfcVars;

    {
      if (!OptDesignatedVars.empty()) {
        std::stringstream ss(OptDesignatedVars);
        std::string token;
        while (std::getline(ss, token, ',')) {
          if (!token.empty()) {
            cfcVars.insert(token);
          }
        }

        llvm::errs() << "Added designated vars: ";
        for (auto &v : cfcVars) {
          llvm::errs() << v << " ";
        }
        llvm::errs() << "\n";

        if (!OptLowfatVar.empty()) {
          cfcVars.insert(OptLowfatVar);
        }
      } else {
        CFCVarCollector collA(*A.CI, cfcVars);
        collA.TraverseDecl(A.CI->getASTContext().getTranslationUnitDecl());
        
        CFCVarCollector collB(*B.CI, cfcVars);
        collB.TraverseDecl(B.CI->getASTContext().getTranslationUnitDecl());
      }

      if (OptLowfatVar.empty()) {
        FilterOutLowfat(cfcVars);
      }
    }

    PatchedVisitor PV(RB, *B.CI, ranges, &cfcVars, AToks, BToks, eq);
    PV.TraverseDecl(B.CI->getASTContext().getTranslationUnitDecl());
    std::vector<ChangedCtrl> changed = PV.Out;
    // exit(112);

    if (changed.empty()) {
      llvm::errs() << "symbolize: no changed conditional statements\n";
      exit(112);
    }

    std::set<unsigned> anchorsA;
    std::map<unsigned, std::set<std::string>> forTargetsA;

    for (const auto &cc : changed) {
      tok::TokenKind wantKind = (cc.kind == CK_For ? tok::kw_for
                                : (cc.kind == CK_If ? tok::kw_if : tok::kw_while));

      int bIdx = FindExactTokenIndex(BToks, *B.CI, cc.kwLocB, wantKind);
      if (bIdx < 0) {
        continue;
      }

      int aIdx = MapBtoAExact(eq, bIdx);

      const std::set<std::string> &merged = cc.vars;

      std::string assigns = BuildKvAssigns(merged);
      std::string calls = BuildCallsStmt(merged);
      // std::string line = assigns + calls;
      std::string line = calls + assigns;

      if (cc.kind == CK_For) {
        if (aIdx >= 0) {
          SourceLocation kwA = A.CI->getSourceManager().getFileLoc(AToks[aIdx].Loc);
          SourceManager &SM = A.CI->getSourceManager();
          unsigned forOff = SM.getFileOffset(SM.getFileLoc(kwA));
          forTargetsA[forOff] = merged;
        } else {
          if (!line.empty()) {
            InsertAt(RA, AB, line);
            gAssignOffA.push_back(A.CI->getSourceManager().getFileOffset(AB));
          }
        }
        continue;
      }

      if (line.empty()) {
        continue;
      }

      if (aIdx >= 0) {
        SourceLocation kwA = A.CI->getSourceManager().getFileLoc(AToks[aIdx].Loc);
        SourceManager &SM = A.CI->getSourceManager();
        unsigned off = SM.getFileOffset(StartOfLine(*A.CI, kwA));
        if (!anchorsA.count(off)) {
          InsertAboveCtrlRaw(RA, *A.CI, kwA, line);
          anchorsA.insert(off);
          gAssignOffA.push_back(off);
        }
      } else {
        SourceLocation whereA = MapBInsertToALoc(*A.CI, *B.CI, AToks, BToks, eq, bIdx, AB, AE);
        SourceLocation lineStart = StartOfLine(*A.CI, whereA);

        AssumeRange AR = FirstAssumeInFunc(*A.CI, FD_A);
        if (AR.valid()) {
          SourceManager &SM = A.CI->getSourceManager();
          if (!SM.isBeforeInTranslationUnit(lineStart, AR.endAfter)) {
            lineStart = AR.lineStart;
          }
        }

        InsertAt(RA, lineStart, line);
        unsigned off = A.CI->getSourceManager().getFileOffset(lineStart);
        gAssignOffA.push_back(off);
      }
    }

    if (!forTargetsA.empty()) {
      ForInitRewriterA FA(RA, *A.CI, forTargetsA);
      FA.TraverseDecl(A.CI->getASTContext().getTranslationUnitDecl());
    }

    std::set<std::string> allAliasVars = cfcVars;
    for (const auto &cc : changed) {
      for (const auto &v : cc.vars) {
        if (NeedsAlias(v)) {
          allAliasVars.insert(v);
        }
      }
    }

    InsertTopDeclsOnce(RA, *A.CI, FD_A, allAliasVars);
    InsertTopDeclsOnce(RB, *B.CI, FD_B, allAliasVars);

    std::vector<unsigned> assumeOffA, assumeOffB;
    {
      AssumeOffsetCollector acA(*A.CI, assumeOffA);
      acA.TraverseDecl(A.CI->getASTContext().getTranslationUnitDecl());

      AssumeOffsetCollector acB(*B.CI, assumeOffB);
      acB.TraverseDecl(B.CI->getASTContext().getTranslationUnitDecl());
    }

    std::sort(gAssignOffA.begin(), gAssignOffA.end());
    std::sort(gAssignOffB.begin(), gAssignOffB.end());
    std::sort(assumeOffA.begin(), assumeOffA.end());
    std::sort(assumeOffB.begin(), assumeOffB.end());

    {
      SourceManager &SMa = A.CI->getSourceManager();
      if (const RewriteBuffer *Buf = RA.getRewriteBufferFor(SMa.getMainFileID())) {
        std::error_code EC;
        llvm::raw_fd_ostream OS(OrigPath.getValue(), EC, SS_OPENFLAG);

        if (EC) {
          llvm::errs() << "write error (orig): " << EC.message() << "\n";
          return 6;
        }
        Buf->write(OS);
      }
    }
    {
      SourceManager &SMb = B.CI->getSourceManager();
      if (const RewriteBuffer *Buf = RB.getRewriteBufferFor(SMb.getMainFileID())) {
        std::error_code EC;
        llvm::raw_fd_ostream OS(PatchPath.getValue(), EC, SS_OPENFLAG);
        
        if (EC) {
          llvm::errs() << "write error (patch): " << EC.message() << "\n";
          return 7;
        }
        Buf->write(OS);
      }
    }
    return 0;
  }
}
