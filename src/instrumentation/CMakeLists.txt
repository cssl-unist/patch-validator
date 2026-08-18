# #########################################################################
# # This file is part of crash-free-fix.
# # Copyright (C) 2016

# # This is free software: you can redistribute it and/or modify
# # it under the terms of the GNU General Public License as published by
# # the Free Software Foundation, either version 3 of the License, or
# # (at your option) any later version.

# # This program is distributed in the hope that it will be useful,
# # but WITHOUT ANY WARRANTY; without even the implied warranty of
# # MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# # GNU General Public License for more details.

# # You should have received a copy of the GNU General Public License
# # along with this program.  If not, see <http://www.gnu.org/licenses/>.
# ###########################################################################

cmake_minimum_required(VERSION 3.10)
project(crash_free_fix_all C CXX)

# ---------- Force Clang/Clang++ (6.0) for the whole project ----------
# If your binaries are just "clang/clang++", change to those.
#set(CMAKE_C_COMPILER   clang-6.0 CACHE STRING "C compiler"   FORCE)
#set(CMAKE_CXX_COMPILER clang++-6.0 CACHE STRING "C++ compiler" FORCE)

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ============================================================
# 1) LLVM / Clang: find once and share across all targets
# ============================================================
find_package(LLVM 6.0 REQUIRED CONFIG)
message(STATUS "Found LLVM ${LLVM_PACKAGE_VERSION} at ${LLVM_DIR}")

include_directories(${LLVM_INCLUDE_DIRS})
add_definitions(${LLVM_DEFINITIONS})

# ---- Clang (prefer CONFIG; otherwise manual find) ----
find_package(Clang 6.0 CONFIG)

set(_CLANG_INC_HINTS
  /usr/lib/llvm-6.0/include
  /usr/include/clang
)
set(_CLANG_LIB_HINTS
  /usr/lib/llvm-6.0/lib
  /usr/lib/llvm-6.0/lib64
  /usr/lib/x86_64-linux-gnu
)

set(CLANG_LIBS)
if(Clang_FOUND)
  message(STATUS "Found Clang (CONFIG) at ${Clang_DIR}")
  include_directories(${CLANG_INCLUDE_DIRS})
  list(APPEND CLANG_LIBS
    clangTooling
    clangFrontend
    clangSerialization
    clangDriver
    clangParse
    clangSema
    clangAnalysis
    clangAST
    clangASTMatchers
    clangEdit
    clangLex
    clangBasic
    clangRewrite
    clangRewriteFrontend
    clangFrontendTool
    clangStaticAnalyzerFrontend
    clangStaticAnalyzerCheckers
    clangStaticAnalyzerCore
    clangCrossTU
    clangIndex
    clangToolingCore
    clangFormat
  )
else()
  message(WARNING "Clang CONFIG not found; manual find_library with hints")
  include_directories(${_CLANG_INC_HINTS})
  foreach(lib
      clangTooling
      clangFrontend
      clangSerialization
      clangDriver
      clangParse
      clangSema
      clangAnalysis
      clangAST
      clangASTMatchers
      clangEdit
      clangLex
      clangBasic
      clangRewrite
      clangRewriteFrontend
      clangFrontendTool
      clangStaticAnalyzerFrontend
      clangStaticAnalyzerCheckers
      clangStaticAnalyzerCore
      clangCrossTU
      clangIndex
      clangToolingCore
      clangFormat
    )
    find_library(${lib}_LIB NAMES ${lib} HINTS ${_CLANG_LIB_HINTS} REQUIRED)
    list(APPEND CLANG_LIBS ${${lib}_LIB})
  endforeach()
  link_directories(${_CLANG_LIB_HINTS})
endif()

# ---- Prefer monolithic shared libLLVM if present; fallback to components ----
find_library(LLVM_SHARED NAMES LLVM-6.0 HINTS ${LLVM_LIBRARY_DIRS} /usr/lib/llvm-6.0/lib)
llvm_map_components_to_libnames(REQ_LLVM
  support
  core
  irreader
  ipo
  instrumentation
  transformutils
  passes
  linker
  bitreader
  bitwriter
  mc
  mcparser
  object
  binaryformat
  profiledata
  coverage
  target
  debuginfodwarf
  debuginfocodeview
)

# ============================================================
# 3) pv_instrument executable (Clang Tooling)
# ============================================================
add_executable(pv_instrument
  pv_instrument.cpp
)

if(LLVM_SHARED)
  message(STATUS "pv_instrument: Linking against shared ${LLVM_SHARED}")
  target_link_libraries(pv_instrument
    ${CLANG_LIBS}
    ${LLVM_SHARED}
  )
else()
  message(WARNING "pv_instrument: Shared libLLVM-6.0.so not found; using component list")
  target_link_libraries(pv_instrument
    -Wl,--start-group
      ${CLANG_LIBS}
      ${REQ_LLVM}
    -Wl,--end-group
  )
endif()

set_target_properties(pv_instrument PROPERTIES
  COMPILE_FLAGS "-fno-rtti"
)

# ============================================================
# 4) Existing tools (GSInserter / SVInserter / select_symbolize)
# ============================================================

# ---- LLVMFuncTracer (MODULE) ----
add_library(LLVMFuncTracer MODULE
  FuncTracer.cpp
)
target_compile_features(LLVMFuncTracer PRIVATE cxx_range_for cxx_auto_type)
set_target_properties(LLVMFuncTracer PROPERTIES
  COMPILE_FLAGS "-fno-rtti"
)

# ---- GSInserter ----
add_executable(GSInserter
  GSInserter.cpp
)
target_compile_features(GSInserter PRIVATE cxx_range_for cxx_auto_type)

if(LLVM_SHARED)
  target_link_libraries(GSInserter
    ${CLANG_LIBS}
    ${LLVM_SHARED}
  )
else()
  target_link_libraries(GSInserter
    ${CLANG_LIBS}
    LLVMX86AsmParser
    LLVMX86Desc
    LLVMX86AsmPrinter
    LLVMX86Info
    LLVMX86Utils
    LLVMipo
    LLVMScalarOpts
    LLVMInstCombine
    LLVMTransformUtils
    LLVMAnalysis
    LLVMTarget
    LLVMOption
    LLVMMCParser
    LLVMMC
    LLVMObject
    LLVMBitReader
    LLVMCore
    LLVMSupport
  )
endif()

set_target_properties(GSInserter PROPERTIES
  COMPILE_FLAGS "-fno-rtti -g"
)

# ---- SVInserter ----
add_executable(SVInserter
  SVInserter.cpp
)
target_compile_features(SVInserter PRIVATE cxx_range_for cxx_auto_type)

if(LLVM_SHARED)
  target_link_libraries(SVInserter
    ${CLANG_LIBS}
    ${LLVM_SHARED}
  )
else()
  target_link_libraries(SVInserter
    ${CLANG_LIBS}
    LLVMX86AsmParser
    LLVMX86Desc
    LLVMX86AsmPrinter
    LLVMX86Info
    LLVMX86Utils
    LLVMipo
    LLVMScalarOpts
    LLVMInstCombine
    LLVMTransformUtils
    LLVMAnalysis
    LLVMTarget
    LLVMOption
    LLVMMCParser
    LLVMMC
    LLVMObject
    LLVMBitReader
    LLVMCore
    LLVMSupport
  )
endif()

set_target_properties(SVInserter PROPERTIES
  COMPILE_FLAGS "-fno-rtti -g"
)

# ---- select_symbolize ----
add_executable(select_symbolize
  select_symbolize.cpp
)
target_compile_features(select_symbolize PRIVATE cxx_range_for cxx_auto_type)

if(LLVM_SHARED)
  target_link_libraries(select_symbolize
    ${CLANG_LIBS}
    ${LLVM_SHARED}
  )
else()
  target_link_libraries(select_symbolize
    ${CLANG_LIBS}
    LLVMX86AsmParser
    LLVMX86Desc
    LLVMX86AsmPrinter
    LLVMX86Info
    LLVMX86Utils
    LLVMipo
    LLVMScalarOpts
    LLVMInstCombine
    LLVMTransformUtils
    LLVMAnalysis
    LLVMTarget
    LLVMOption
    LLVMMCParser
    LLVMMC
    LLVMObject
    LLVMBitReader
    LLVMCore
    LLVMSupport
  )
endif()

set_target_properties(select_symbolize PROPERTIES
  COMPILE_FLAGS "-fno-rtti -g"
)

# ============================================================
# 5) Python utilities (copy alongside binaries)
# ============================================================
configure_file(ProjPreprocessor.py ProjPreprocessor.py COPYONLY)
configure_file(FuncTracer.py FuncTracer.py COPYONLY)
configure_file(__init__.py __init__.py COPYONLY)
configure_file(SymVarInserter.py SymVarInserter.py COPYONLY)
configure_file(SelSymbolizer.py SelSymbolizer.py COPYONLY)
configure_file(instrumentation_utils.py instrumentation_utils.py COPYONLY)
