#!/usr/bin/env python3
# -*- coding: utf-8 -*-

import argparse, os, csv, re, sys
from z3 import *

# ----------------- tiny S-expression parser -----------------

OPS = {"And","Or","Not","Eq","Ne","Distinct",
       "Slt","Sle","Sgt","Sge","Ult","Ule","Ugt","Uge",
       "Add","Sub","Mul","Shl","LShr","AShr","Read"}

BOOL_LITS = {"true", "false"}

def sexpr_tokenize(s: str):
    out, buf = [], []
    def flush():
        if buf:
            out.append(''.join(buf)); buf.clear()
    for ch in s:
        if ch in '()':
            flush(); out.append(ch)
        elif ch.isspace():
            flush()
        else:
            buf.append(ch)
    flush()
    return out

# Build the nested-list form, e.g. ['Add', 'x', ['Mul', 'y', 'z']].
# Iterative (explicit stack) so deeply nested KLEE constraints do not exceed the
# Python recursion limit (a recursive descent parser blows up on long Read/And
# chains coming out of loops).
def parse_sexpr_string(s: str):
    toks = sexpr_tokenize(s)
    if not toks:
        return None
    stack = []
    result = None
    done = False
    for t in toks:
        if done:
            raise ValueError("extra tokens at end")
        if t == '(':
            new = []
            if stack:
                stack[-1].append(new)
            stack.append(new)
        elif t == ')':
            if not stack:
                raise ValueError("unexpected ')'")
            finished = stack.pop()
            if not stack:
                result = finished
                done = True
        else:
            if stack:
                stack[-1].append(t)
            else:
                result = t
                done = True
    if stack:
        raise ValueError("unbalanced parens")
    return result

# ----------------- helpers (BitVec(32) + Bool-normalization) -----------------

def is_int_atom(x: str):
    return re.fullmatch(r'-?\d+', x) or re.fullmatch(r'#x[0-9a-fA-F]+', x)

def is_bool_atom(x: str):
    return x.lower() in BOOL_LITS

def bv32_const(atom: str):
    if atom.startswith('#x'):
        val = int(atom[2:], 16)
    else:
        val = int(atom, 10)
    return BitVecVal(val, 32)

def collect_names_from_ast(ast, names: set):
    stack = [ast]
    while stack:
        node = stack.pop()
        if isinstance(node, str):
            xl = node.lower()
            if (not is_int_atom(node)) and (node not in OPS) and (xl not in BOOL_LITS):
                names.add(node)
        elif isinstance(node, list):
            stack.extend(node)

def is_value_const(x):
    return is_int_value(x) or is_bv_value(x) or is_true(x) or is_false(x)

def ensure_bool(e):
    if is_bool(e):
        return e
    if is_bv(e) or is_int(e):
        return e != 0
    raise TypeError(f"expected Bool/BitVec/Int expr, got: {e}")

def bool_to_bv32(e):
    if is_bv(e):
        return e
    if is_bool(e):
        return If(e, BitVecVal(1, 32), BitVecVal(0, 32))
    if is_int(e):
        return BitVecVal(e.as_long(), 32)
    raise TypeError(f"expected Bool/BitVec/Int for arith, got: {e}")

def to_z3_bv(ast, symtab: dict):
    if isinstance(ast, str):
        xl = ast.lower()
        if xl == "true":
            return BoolVal(True)
        if xl == "false":
            return BoolVal(False)
        if is_int_atom(ast):
            return bv32_const(ast)
        if ast not in symtab:
            symtab[ast] = BitVec(ast, 32)
        return symtab[ast]

    if not isinstance(ast, list) or not ast:
        raise ValueError(f"bad node: {ast}")

    op, *args = ast
    z = lambda e: to_z3_bv(e, symtab)

    if op == "And":
        zs = [z(a) for a in args]
        if all(is_bool(e) for e in zs):
            return And(*zs)
        if all(is_bv(e) for e in zs):
            acc = zs[0]
            for e in zs[1:]:
                acc = acc & e
            return acc
        return And(*[ensure_bool(e) for e in zs])

    if op == "Or":
        zs = [z(a) for a in args]
        if all(is_bool(e) for e in zs):
            return Or(*zs)
        if all(is_bv(e) for e in zs):
            acc = zs[0]
            for e in zs[1:]:
                acc = acc | e
            return acc
        return Or(*[ensure_bool(e) for e in zs])

    if op == "Not":
        a = z(args[0])
        if is_bool(a):
            return Not(a)
        if is_bv(a):
            return ~a
        return Not(ensure_bool(a))

    if op == "Eq":
        a, b = z(args[0]), z(args[1])
        if is_bool(a) and is_bool(b):
            return a == b
        if is_bv(a) and is_bv(b):
            return a == b
        a_bv = bool_to_bv32(a)
        b_bv = bool_to_bv32(b)
        return a_bv == b_bv

    if op in ("Ne","Distinct"):
        a, b = z(args[0]), z(args[1])
        if is_bool(a) and is_bool(b):
            return a != b
        if is_bv(a) and is_bv(b):
            return a != b
        a_bv = bool_to_bv32(a)
        b_bv = bool_to_bv32(b)
        return a_bv != b_bv

    if op == "Slt":
        a, b = bool_to_bv32(z(args[0])), bool_to_bv32(z(args[1]))
        return a < b
    if op == "Sle":
        a, b = bool_to_bv32(z(args[0])), bool_to_bv32(z(args[1]))
        return a <= b
    if op == "Sgt":
        a, b = bool_to_bv32(z(args[0])), bool_to_bv32(z(args[1]))
        return a > b
    if op == "Sge":
        a, b = bool_to_bv32(z(args[0])), bool_to_bv32(z(args[1]))
        return a >= b

    if op == "Ult":
        a, b = bool_to_bv32(z(args[0])), bool_to_bv32(z(args[1]))
        return ULT(a, b)
    if op == "Ule":
        a, b = bool_to_bv32(z(args[0])), bool_to_bv32(z(args[1]))
        return ULE(a, b)
    if op == "Ugt":
        a, b = bool_to_bv32(z(args[0])), bool_to_bv32(z(args[1]))
        return UGT(a, b)
    if op == "Uge":
        a, b = bool_to_bv32(z(args[0])), bool_to_bv32(z(args[1]))
        return UGE(a, b)

    if op == "Add":
        zs = [bool_to_bv32(z(a)) for a in args]
        acc = zs[0]
        for e in zs[1:]:
            acc = acc + e
        return acc

    if op == "Sub":
        a, b = bool_to_bv32(z(args[0])), bool_to_bv32(z(args[1]))
        return a - b

    if op == "Mul":
        zs = [bool_to_bv32(z(a)) for a in args]
        acc = zs[0]
        for e in zs[1:]:
            acc = acc * e
        return acc

    if op == "Shl":
        a, b = bool_to_bv32(z(args[0])), bool_to_bv32(z(args[1]))
        return a << b
    if op == "LShr":
        a, b = bool_to_bv32(z(args[0])), bool_to_bv32(z(args[1]))
        return LShR(a, b)
    if op == "AShr":
        a, b = bool_to_bv32(z(args[0])), bool_to_bv32(z(args[1]))
        return a >> b

    if op == "Read":
        if not args:
            raise ValueError("Read operation requires at least one argument")

        var_arg = args[-1]

        if isinstance(var_arg, list):
            return z(var_arg)

        if isinstance(var_arg, str):
            if not is_int_atom(var_arg):
                if var_arg not in symtab:
                    symtab[var_arg] = BitVec(var_arg, 32)
                return symtab[var_arg]
            return bv32_const(var_arg)

        raise ValueError(f"Read operation with unexpected argument: {var_arg}")

    raise ValueError(f"unsupported op: {op}")

def collect_free_vars(e):
    out = set()
    def walk(x):
        if is_const(x) and x.decl().arity()==0 and not is_value_const(x):
            out.add(x)
        for c in x.children():
            walk(c)
    walk(e); return out

def exists_project(expr, keep_names: set):
    vs = collect_free_vars(expr)
    others = [v for v in vs if v.decl().name() not in keep_names]
    body = ensure_bool(expr)
    return Exists(others, body) if others else body

def cfc_to_and_if_implies(e):
    if is_or(e) and len(e.children()) == 2 and is_not(e.children()[0]):
        A = e.children()[0].children()[0]
        B = e.children()[1]
        return And(ensure_bool(A), ensure_bool(B))
    return e

def sat_subset(A, B):
    s = Solver()
    s.add(And(ensure_bool(A), Not(ensure_bool(B))))
    r = s.check()
    return r == unsat, (s.model() if r == sat else None)

# ----------------- parsers -----------------

def parse_expr_file(path):
    with open(path, 'r', encoding='utf-8', errors='ignore') as f:
        text = f.read()
    ast = parse_sexpr_string(text)
    names = set(); collect_names_from_ast(ast, names)
    symtab = { n: BitVec(n, 32) for n in names }
    expr = to_z3_bv(ast, symtab)
    return expr, names

# ----------------- main -----------------
def _one_line_model(m):
    if m is None:
        return ""
    return repr(m).replace("\n", " ")

def _parse_exclude_vars(s: str):
    if not s: return set()
    return {t.strip() for t in s.split(',') if t.strip()}

def main():
    ap = argparse.ArgumentParser(description="OC(A∧B) vs PC(A∧C) implication checker (OC -> PC, BitVec(32) model)")
    ap.add_argument("--cfc", required=True,
                    help="path to OC formula file (e.g., constraints.txt)")
    ap.add_argument("--precondition", required=True,
                    help="path to PC formula file (e.g., precondition.txt)")
    ap.add_argument("--treat-cfc-as-implies", action="store_true",
                    help="interpret OC as (Or (Not A) B) and normalise to And(A,B) before comparison")
    ap.add_argument("--auto-project-from-cfc", action="store_true",
                    help="only use variables appearing in OC (applied before --exclude-vars)")
    ap.add_argument("--exclude-vars", default="model_version",
                    help="comma-separated variable names to exclude from comparison (default: model_version)")
    ap.add_argument("--ascii_header", action="store_true",
                    help="write CSV with ascii header")
    ap.add_argument("--out", default="subset_report.csv")
    ap.add_argument("--patchID", default="")
    args = ap.parse_args()

    if not os.path.isfile(args.cfc):
        raise AssertionError(f"--cfc must be a file: {args.cfc}")
    if os.path.basename(args.cfc) != "constraints.txt":
        raise AssertionError(f"--cfc must point to 'constraints.txt', got: {args.cfc}")

    if not os.path.isfile(args.precondition):
        raise AssertionError(f"--precondition must be a valid file path: {args.precondition}")
    if os.path.basename(args.precondition) != "precondition.txt":
        raise AssertionError(f"--precondition must point to 'precondition.txt', got: {args.precondition}")

    oc_path = args.cfc
    pc_path = args.precondition

    exclude_set = _parse_exclude_vars(args.exclude_vars)
    rows = []
    pairs = [(oc_path, pc_path)]

    for oc_path, pc_path in pairs:
        try:
            oc_expr, oc_vars = parse_expr_file(oc_path)
            if args.treat_cfc_as_implies:
                oc_expr = cfc_to_and_if_implies(oc_expr)

            pc_expr, pc_vars = parse_expr_file(pc_path)

            if args.auto_project_from_cfc:
                base_proj = set(oc_vars)
            else:
                base_proj = set(oc_vars) | set(pc_vars)

            proj = base_proj - exclude_set

            OC = exists_project(oc_expr, proj)
            PC = exists_project(pc_expr, proj)

            oc_in_pc, m1 = sat_subset(OC, PC)
            pc_in_oc, m2 = sat_subset(PC, OC)
            eq = oc_in_pc and pc_in_oc

            rows.append([args.patchID, oc_path, pc_path,
                        oc_in_pc, pc_in_oc, eq,
                        _one_line_model(m1),
                        _one_line_model(m2)])
                        
        except Exception as e:
            rows.append([args.patchID, oc_path, pc_path,
                         None, None, None,
                         f"ERROR: {e}", ""])

    write_header = not os.path.exists(args.out)
    mode = 'w' if write_header else 'a'

    with open(args.out, mode, newline='', encoding='utf-8') as f:
        w = csv.writer(f)
        if write_header:
            if args.ascii_header:
                headers = ["","oc_path","pc_path",
                           "OC_subset_PC","PC_subset_OC","Equal",
                           "model_for(OC_and_not_PC)",
                           "model_for(PC_and_not_OC)"]
            else:
                headers = ["","oc_path","pc_path",
                           "OC_subset_PC","PC_subset_OC","Equal",
                           "model_for(OC∧¬PC)",
                           "model_for(PC∧¬OC)"]
            w.writerow(headers)

        w.writerows(rows)

    print(f"[OK] wrote {args.out}")


if __name__ == "__main__":
    import threading

    # to_z3_bv() still recurses over the AST depth. Raise the Python recursion
    # limit and run on a worker thread with a large C stack so deep (but valid)
    # KLEE constraints are converted instead of failing with
    # "maximum recursion depth exceeded".
    sys.setrecursionlimit(1_000_000)
    threading.stack_size(512 * 1024 * 1024)

    _result = {}

    def _run():
        try:
            main()
        except BaseException as e:  # propagate to the process exit status
            _result["exc"] = e

    _t = threading.Thread(target=_run)
    _t.start()
    _t.join()

    if "exc" in _result:
        raise _result["exc"]
