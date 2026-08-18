#include <sstream>
#include <string>
#include <fstream>
#include <vector>
#include <regex>
#include <cstdlib>
#include <algorithm>
#include <set>

#include "clang/AST/AST.h"
#include "clang/AST/ASTConsumer.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/FrontendActions.h"
#include "clang/Rewrite/Core/Rewriter.h"
#include "clang/Tooling/Tooling.h"
#include "clang/Tooling/CommonOptionsParser.h"
#include "clang/Tooling/CompilationDatabase.h"
#include "clang/Lex/Lexer.h"
#include "clang/Basic/TokenKinds.h"
#include "llvm/Support/raw_ostream.h"

using namespace clang;
using namespace clang::tooling;

static llvm::cl::OptionCategory PVCategory("pv instrument");

static llvm::cl::opt<std::string>
    PatchedFuncOpt("patched-func",
                   llvm::cl::desc("patched function name (for seed)"),
                   llvm::cl::value_desc("name"), llvm::cl::init(""),
                   llvm::cl::cat(PVCategory));

static llvm::cl::opt<std::string>
    ReportSiteOpt("report-site",
                  llvm::cl::desc("file:line to insert pv_report_labels"),
                  llvm::cl::value_desc("path:line"), llvm::cl::init(""),
                  llvm::cl::cat(PVCategory));

static llvm::cl::opt<std::string>
    CFCOpt("cfc",
           llvm::cl::desc("CFC expression; only LHS vars will be reported"),
           llvm::cl::value_desc("expr"), llvm::cl::init(""),
           llvm::cl::cat(PVCategory));

static llvm::cl::list<std::string>
    UnitSpecs("unit", llvm::cl::desc("per-file spec: <abs-path>:\"<cflags>\""),
              llvm::cl::ZeroOrMore, llvm::cl::cat(PVCategory));

/* ===================== utils ===================== */

static std::string getBaseName(const std::string &path) {
  auto pos = path.rfind('/');
  if (pos == std::string::npos) {
    return path;
  }
  return path.substr(pos + 1);
}

static std::vector<std::string> extractLHSVarsFromCFC(const std::string &expr) {
  std::vector<std::string> vars;
  if (expr.empty()) {
    return vars;
  }

  static const char *ops[] = {"<=", ">=", "==", "!=", "<", ">"};
  size_t cut = std::string::npos;

  for (auto op : ops) {
    size_t p = expr.find(op);

    if (p != std::string::npos) {
      if (cut == std::string::npos || p < cut) {
        cut = p;
      }
    }
  }

  std::string lhs;

  if (cut == std::string::npos) {
    lhs = expr;
  }
  else {
    lhs = expr.substr(0, cut);
  }

  std::regex idre("([a-zA-Z_][a-zA-Z0-9_]*)");
  auto begin = std::sregex_iterator(lhs.begin(), lhs.end(), idre);
  auto end = std::sregex_iterator();

  for (auto it = begin; it != end; ++it) {
    vars.push_back((*it)[1].str());
  }

  return vars;
}

static bool parseUnitSpec(const std::string &spec, std::string &outFile,
                          std::vector<std::string> &outFlags) {
  auto pos = spec.find(':');
  if (pos == std::string::npos) {
    return false;
  }

  outFile = spec.substr(0, pos);
  std::string flagsStr = spec.substr(pos + 1);

  if (flagsStr.size() >= 2 && flagsStr.front() == '"' && flagsStr.back() == '"') {
    flagsStr = flagsStr.substr(1, flagsStr.size() - 2);
  }

  std::istringstream iss(flagsStr);
  std::string tok;

  while (iss >> tok) {
    outFlags.push_back(tok);
  }

  return true;
}

/* ====== insertion data ====== */
struct PendingInsert {
  unsigned Offset;
  std::string Text;
};

/* ===================== Visitor ===================== */

class PVVisitor : public RecursiveASTVisitor<PVVisitor> {
public:
  PVVisitor(Rewriter &R, CompilerInstance &CI, const std::string &reportSite,
            const std::vector<std::string> &reportVars,
            const std::string &patchedFunc)
      : TheRewriter(R), CI(CI), ReportSite(reportSite), ReportVars(reportVars),
        PatchedFunc(patchedFunc), HeaderInserted(false), InPatchedFunc(false),
        ReportLine(0) {

    if (!ReportSite.empty()) {
      auto pos = ReportSite.rfind(':');
      if (pos != std::string::npos) {
        ReportFile = ReportSite.substr(0, pos); // basename expected
        ReportLine = (unsigned)atoi(ReportSite.substr(pos + 1).c_str());
      }
    }
  }

  bool VisitFunctionDecl(FunctionDecl *FD) {
    if (!FD->hasBody()) {
      return true;
    }

    InPatchedFunc = (!PatchedFunc.empty() && FD->getNameAsString() == PatchedFunc);

    if (InPatchedFunc) {
      insertHeaderOnce();

      Stmt *Body = FD->getBody();
      SourceLocation LBrace = Body->getLocStart();
      addInsertionAfterToken(LBrace, "\nPV_PATCHED_SCOPE;\n");
    }

    return true;
  }

  bool VisitStmt(Stmt *S) {
    SourceManager &SM = CI.getSourceManager();
    LangOptions &LO = CI.getLangOpts();

    if (InPatchedFunc) {
      if (auto *DS = llvm::dyn_cast<DeclStmt>(S)) {
        if (DS->isSingleDecl()) {
          auto *VD = llvm::dyn_cast<VarDecl>(DS->getSingleDecl());
          if (VD && VD->hasInit()) {
            std::string name = VD->getNameAsString();
            std::string where = locStr(VD->getLocation());

            std::ostringstream code;
            code << "\n/* pv seed decl-init */ "
                 << "pv_seed_if_clean((void*)&" << name << ", sizeof(" << name
                 << "), \"" << name << "@" << where << "\");";

            SourceLocation after = locAfterStmt(DS);
            addInsertionAt(after, code.str());
          }
        }
      }

      if (auto *BO = llvm::dyn_cast<BinaryOperator>(S)) {
        if (BO->isAssignmentOp()) {
          std::string pretty, addrExpr, sizeofExpr;
          buildSeedTarget(BO->getLHS()->IgnoreParenCasts(), pretty, addrExpr,
                          sizeofExpr, SM, LO);

          std::ostringstream code;
          code << "/* pv seed assign */ "
               << "pv_seed_if_clean(" << addrExpr << ", " << sizeofExpr
               << ", \"" << pretty << "@" << locStr(BO->getExprLoc())
               << "\");\n";

          SourceLocation after = locAfterStmt(S);
          addInsertionAt(after, code.str());
        }
      }

      if (auto *CAO = llvm::dyn_cast<CompoundAssignOperator>(S)) {
        std::string pretty, addrExpr, sizeofExpr;
        buildSeedTarget(CAO->getLHS()->IgnoreParenCasts(), pretty, addrExpr,
                        sizeofExpr, SM, LO);

        std::ostringstream code;
        code << "/* pv seed compound */ "
             << "pv_seed_if_clean(" << addrExpr << ", " << sizeofExpr << ", \""
             << pretty << "@" << locStr(CAO->getExprLoc()) << "\");\n";

        SourceLocation after = locAfterStmt(S);
        addInsertionAt(after, code.str());
      }
    }

    if (!ReportSite.empty()) {
      FullSourceLoc FSL = CI.getASTContext().getFullLoc(S->getLocStart());
      if (FSL.isValid()) {
        unsigned line = FSL.getLineNumber();
        std::string full = SM.getFilename(FSL).str();
        std::string base = getBaseName(full);

        if (base == ReportFile && line == ReportLine) {
          if (ReportedLines.count(line)) {
            return true;
          }

          insertHeaderOnce();

          std::ostringstream inj;
          for (const auto &v : ReportVars) {
            if (v.empty()) {
              continue;
            }
            inj << "pv_report_labels((void*)&" << v << ", sizeof(" << v
                << "), \"" << ReportSite << "\");\n";
          }

          unsigned off = SM.getFileOffset(S->getLocStart());
          PendingInsert pi;
          pi.Offset = off;
          pi.Text = inj.str();
          Inserts.push_back(pi);

          ReportedLines.insert(line);
        }
      }
    }

    return true;
  }

  const std::vector<PendingInsert> &getInsertions() const {
    return Inserts;
  }

private:
  Rewriter &TheRewriter;
  CompilerInstance &CI;
  std::string ReportSite;
  std::vector<std::string> ReportVars;
  std::string PatchedFunc;

  std::string ReportFile;
  unsigned ReportLine;

  bool HeaderInserted;
  bool InPatchedFunc;

  std::vector<PendingInsert> Inserts;

  std::set<unsigned> ReportedLines;

  void insertHeaderOnce() {
    if (HeaderInserted) {
      return;
    }
    
    SourceManager &SM = CI.getSourceManager();
    FileID FID = SM.getMainFileID();
    SourceLocation Start = SM.getLocForStartOfFile(FID);
    PendingInsert pi;
    
    pi.Offset = SM.getFileOffset(Start);
    pi.Text = "#include \"pv_rt.h\"\n";
    Inserts.push_back(pi);
    HeaderInserted = true;
  }

  std::string locStr(SourceLocation L) {
    SourceManager &SM = CI.getSourceManager();
    PresumedLoc P = SM.getPresumedLoc(L);
    
    if (!P.isValid()) {
      return "?:?";
    }

    std::string base = getBaseName(P.getFilename());
    std::ostringstream os;

    os << base << ":" << P.getLine();
    return os.str();
  }

  void buildSeedTarget(Expr *LHS, std::string &pretty, std::string &addrExpr,
                       std::string &sizeofExpr, SourceManager &SM,
                       LangOptions &LO) {
    if (auto *DRE = llvm::dyn_cast<DeclRefExpr>(LHS)) {
      pretty = DRE->getNameInfo().getAsString();
      addrExpr = "((void*)&" + pretty + ")";
      sizeofExpr = "sizeof(" + pretty + ")";
    } 
    else if (auto *ME = llvm::dyn_cast<MemberExpr>(LHS)) {
      std::string base =
          Lexer::getSourceText(CharSourceRange::getTokenRange(ME->getBase()->getSourceRange()), SM, LO).str();
      std::string field = ME->getMemberNameInfo().getAsString();

      pretty = base + (ME->isArrow() ? "->" : ".") + field;
      addrExpr = "((void*)&(" + pretty + "))";
      sizeofExpr = "sizeof(" + pretty + ")";
    } 
    else if (auto *ASE = llvm::dyn_cast<ArraySubscriptExpr>(LHS)) {
      std::string base =
          Lexer::getSourceText(CharSourceRange::getTokenRange(ASE->getBase()->getSourceRange()), SM, LO).str();
      std::string idx =
          Lexer::getSourceText(CharSourceRange::getTokenRange(ASE->getIdx()->getSourceRange()), SM, LO).str();

      pretty = base + "[" + idx + "]";
      addrExpr = "((void*)&(" + pretty + "))";
      sizeofExpr = "sizeof((" + base + ")[0])";
    } 
    else {
      std::string txt =
          Lexer::getSourceText(CharSourceRange::getTokenRange(LHS->getSourceRange()), SM, LO).str();

      pretty = txt;
      addrExpr = "((void*)&(" + txt + "))";
      sizeofExpr = "sizeof(" + txt + ")";
    }
  }

  SourceLocation locAfterStmt(Stmt *S) {
    SourceManager &SM = CI.getSourceManager();
    LangOptions &LO = CI.getLangOpts();

    SourceLocation afterSemi = Lexer::findLocationAfterToken(S->getLocEnd(), tok::semi, SM, LO, /*SkipTrailingWhitespaceAndNewLine=*/true);

    if (afterSemi.isValid()) {
      return afterSemi;
    }

    return Lexer::getLocForEndOfToken(S->getLocEnd(), 0, SM, LO);
  }

  void addInsertionAt(SourceLocation Loc, const std::string &Text) {
    SourceManager &SM = CI.getSourceManager();
    unsigned off = SM.getFileOffset(Loc);
    PendingInsert pi;
    pi.Offset = off;
    pi.Text = Text;
    Inserts.push_back(pi);
  }

  void addInsertionAfterToken(SourceLocation Loc, const std::string &Text) {
    SourceManager &SM = CI.getSourceManager();
    unsigned off = SM.getFileOffset(Lexer::getLocForEndOfToken(Loc, 0, SM, CI.getLangOpts()));
    PendingInsert pi;
    pi.Offset = off;
    pi.Text = Text;
    Inserts.push_back(pi);
  }
};

/* ===================== Consumer ===================== */

class PVConsumer : public ASTConsumer {
public:
  PVConsumer(Rewriter &R, CompilerInstance &CI, const std::string &reportSite,
             const std::vector<std::string> &reportVars,
             const std::string &patchedFunc)
      : Visitor(R, CI, reportSite, reportVars, patchedFunc) {
  }

  bool HandleTopLevelDecl(DeclGroupRef DR) override {
    for (auto it = DR.begin(), e = DR.end(); it != e; ++it) {
      Visitor.TraverseDecl(*it);
    }
    return true;
  }

  PVVisitor &getVisitor() {
    return Visitor;
  }

private:
  PVVisitor Visitor;
};

/* ===================== Action ===================== */

class PVAction : public ASTFrontendAction {
public:
  PVAction(const std::string &reportSite,
           const std::vector<std::string> &reportVars,
           const std::string &patchedFunc)
      : ReportSite(reportSite), ReportVars(reportVars),
        PatchedFunc(patchedFunc), ConsumerPtr(nullptr) {
  }

  std::unique_ptr<ASTConsumer> CreateASTConsumer(CompilerInstance &CI,
                                                 StringRef InFile) override {
    TheRewriter.setSourceMgr(CI.getSourceManager(), CI.getLangOpts());
    ConsumerPtr = new PVConsumer(TheRewriter, CI, ReportSite, ReportVars, PatchedFunc);
    return std::unique_ptr<ASTConsumer>(ConsumerPtr);
  }

  void EndSourceFileAction() override {
    SourceManager &SM = TheRewriter.getSourceMgr();
    FileID FID = SM.getMainFileID();

    std::vector<PendingInsert> ins = ConsumerPtr->getVisitor().getInsertions();

    std::sort(ins.begin(), ins.end(),
              [](const PendingInsert &a, const PendingInsert &b) {
                return a.Offset > b.Offset;
              });

    for (const auto &pi : ins) {
      SourceLocation Loc = SM.getLocForStartOfFile(FID).getLocWithOffset(pi.Offset);
      TheRewriter.InsertText(Loc, pi.Text, false, true);
    }

    std::string fileName = SM.getFileEntryForID(FID)->getName().str();

    std::string out;
    llvm::raw_string_ostream os(out);
    TheRewriter.getEditBuffer(FID).write(os);
    os.flush();

    if (!out.empty()) {
      std::ofstream ofs(fileName);
      ofs << out;
      ofs.close();
      llvm::errs() << "pv_instrument: rewritten " << fileName << "\n";
    } 
    else {
      llvm::errs() << "pv_instrument: no-change " << fileName << "\n";
    }
  }

private:
  Rewriter TheRewriter;
  std::string ReportSite;
  std::vector<std::string> ReportVars;
  std::string PatchedFunc;
  PVConsumer *ConsumerPtr;
};

/* ===================== Factory (LLVM 6) ===================== */

class PVActionFactory : public clang::tooling::FrontendActionFactory {
public:
  PVActionFactory(const std::string &reportSite,
                  const std::vector<std::string> &reportVars,
                  const std::string &patchedFunc)
      : RS(reportSite), RV(reportVars), PF(patchedFunc) {
  }

  clang::FrontendAction *create() override {
    return new PVAction(RS, RV, PF);
  }

private:
  std::string RS;
  std::vector<std::string> RV;
  std::string PF;
};

/* ===================== main ===================== */

int main(int argc, const char **argv) {
  llvm::cl::HideUnrelatedOptions(PVCategory);
  llvm::cl::ParseCommandLineOptions(argc, argv, "pv instrument\n");

  std::vector<std::string> reportVars = extractLHSVarsFromCFC(CFCOpt);
  int finalStatus = 0;

  if (!UnitSpecs.empty()) {
    for (const auto &spec : UnitSpecs) {
      std::string file;
      std::vector<std::string> flags;

      if (!parseUnitSpec(spec, file, flags)) {
        llvm::errs() << "pv_instrument: bad --unit spec: " << spec << "\n";
        finalStatus = 1;
        continue;
      }

      FixedCompilationDatabase CDB(".", flags);
      std::vector<std::string> single{file};
      ClangTool Tool(CDB, single);

      PVActionFactory Factory(ReportSiteOpt, reportVars, PatchedFuncOpt);
      int r = Tool.run(&Factory);
      if (r) {
        finalStatus = r;
      }
    }
    return finalStatus;
  }

  {
    CommonOptionsParser OP(argc, argv, PVCategory);
    ClangTool Tool(OP.getCompilations(), OP.getSourcePathList());
    PVActionFactory Factory(ReportSiteOpt, reportVars, PatchedFuncOpt);
    return Tool.run(&Factory);
  }
}
