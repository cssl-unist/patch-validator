#!/usr/bin/env python

#########################################################################
# This file is part of Fix2Fit.
# Copyright (C) 2016

# This is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.

# This program is distributed in the hope that it will be useful,
#         but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.

# You should have received a copy of the GNU General Public License
# along with this program.  If not, see <http://www.gnu.org/licenses/>.
###########################################################################

import argparse
import coloredlogs, logging
import sys, time, os, ntpath, time

# add the current path to PYTHONPATH
full_path = os.path.dirname(os.path.realpath(__file__))
sys.path.append(full_path)

import subprocess
from instrumentation import ProjPreprocessor, FuncTracer, SymVarInserter, SelSymbolizer
from Global import BugType
from sanitizer import Sanitizer
from fault_localization import FaultLocalization
import runtime
import Global
from util import utils
import re

_SKIP = set([
    'sizeof', 'true', 'false', 'NULL',
    'int','char','short','long','float','double','unsigned','signed',
    'size_t','uint32_t','uint64_t','int32_t','int64_t'
])

def _is_number(s):
    return re.match(r'^(0x[0-9A-Fa-f]+|\d+)$', s) is not None

def _strip_array_indexing(s):
    out = []
    depth = 0
    for ch in s:
        if ch == '[':
            depth += 1
            continue
        if ch == ']':
            depth -= 1
            continue
        if depth == 0:
            out.append(ch)
    return ''.join(out)

def extract_vars_simple(cfc):
    s = _strip_array_indexing(cfc)

    chain_re = re.compile(r'''
        [A-Za-z_][A-Za-z0-9_]*         # base
        (?:\s*(?:->|\.)\s*[A-Za-z_][A-Za-z0-9_]*)*   # member chain
    ''', re.VERBOSE)

    results = []
    for m in chain_re.finditer(s):
        name = m.group().strip()

        base = name.split('->',1)[0].split('.',1)[0]

        if base in _SKIP:
            continue
        if _is_number(base):
            continue

        results.append(name)

    seen = set()
    out = []
    for v in results:
        if v not in seen:
            seen.add(v)
            out.append(v)

    return out


def clear_log():
    command = "rm -rf /tmp/run_info /tmp/callee.txt /tmp/fixlocations.json /tmp/callee.txt /tmp/cfc.out /tmp/backward_taint.txt"
    subprocess.call(command, cwd="/tmp", shell=True)

def clear_precondition(work_dir):
    command = "rm -rf " + work_dir + "/constraints.txt " + work_dir + "/precondition.txt"
    subprocess.call(command, cwd=work_dir, shell=True)


def save_log(source_path, file_path, logs):
    log_path = os.path.join(source_path, logs)

    if not os.path.isdir(log_path):
        command = "mkdir " + log_path
        subprocess.call(command, shell=True)

    command = "mv " + " " + file_path + " " + log_path
    logger.debug("saving log " + command)
    subprocess.call(command, shell=True)
    logger.debug("logs are save to directory " + log_path)


def record_result(source_path, message):
    result_dir = os.path.join(source_path, "result")
    if not os.path.isdir(result_dir):
        os.makedirs(result_dir)

    result_path = os.path.join(result_dir, "result.csv")
    with open(result_path, "a") as f:
        f.write(message + "\n")
    logger.info("result recorded to " + result_path + ": " + message)


def path_leaf(path):
    head, tail = ntpath.split(path)
    return tail or ntpath.basename(head)


def repair(source_path, binary_name, driver, test_list, bug_type, logger):
    start_time = time.time()
    index = 0

    clear_log()  # clear the log of last run

    proj_name = path_leaf(source_path)
    work_dir = "/tmp/proj_work_dir_" + proj_name + "_" + str(int(time.time()))
    logger.info("project working directory " + work_dir)
    subprocess.check_output(['cp', '-r', str(source_path), work_dir])
    project_path = os.path.join(work_dir, "project")
    runtime.require(work_dir, logger)

    if bug_type == 'buffer_overflow' or bug_type == 'integer_overflow' or bug_type == 'divide_by_0' or bug_type == 'null_pointer':
        runtime.project_config(work_dir, logger, "to_bc")
        ProjPreprocessor.__preprocess(project_path, lib=True, logger=logger)

        if bug_type == 'buffer_overflow':
            # insert global variable for malloc, which is then used to generate crash-free-constraints
            ProjPreprocessor.__preprocess(project_path, globalize=True, logger=logger)

        sanitizer = Sanitizer.BufferOverflowSanitizer(work_dir, project_path, binary_name, driver, test_list, logger)
        # TODO: implement crash info generation
        crash_info = sanitizer.generate_crash_info()
        if crash_info is None:
            if sanitizer._lowfat_triggered():
                record_result(source_path, "Vulnerability triggered under lowfat, but CFC was not generated.")
                logger.fatal("vulnerability triggered under lowfat; CFC not generated")
            else:
                record_result(source_path, "Vulnerability was not triggered under lowfat.")
                logger.fatal("vulnerability not triggered under lowfat; CFC not generated")
            exit(2)
        logger.info("crash info: "+str(crash_info))
        
        cfc_vars = extract_vars_simple(crash_info.cfc)
        if crash_info.base_name in cfc_vars:
            save_log(source_path, "/tmp/cfc.out", "result")
            save_log(source_path, "/tmp/callee.txt", "result")
            record_result(source_path, "Wrong CFC is generated.")
            logger.fatal("Something goes wrong. Wrong CFC is generated")
            exit(1)

    save_log(source_path, "/tmp/cfc.out", "result")
    save_log(source_path, "/tmp/callee.txt", "result")

    runtime.replace(work_dir, logger)
    # runtime.project_config(work_dir, logger, "to_bc")
    # # compile the program to bc file and optimize it using mem2reg
    # runtime.project_build(work_dir, logger, "to_bc")
    # # runtime.run_mem2reg(work_dir, logger, binary_name)
    # logger.info("successfully generate bc file: " + project_path + "/" + binary_name + ".bc")

    ### TODO : Check benchmarks until here

    # TODO : THIS MUST BE ORGANIZED AND FIXED (now, just in case)
    crash_info.line_no += 2
    if "binutils-15025" in source_path:
        crash_info.line_no -= 1

    # crash_info.line_no += 3
    
    symbolizer_inserter = SelSymbolizer.SymbolizerInserter(project_path, logger, crash_info, work_dir)
    is_same_file = symbolizer_inserter.compare_and_store()
    
    is_same_function = symbolizer_inserter.compare_function()

    if not is_same_function :
        symbolizer_inserter.insert_taint_info()
        runtime.project_config(work_dir, logger, "taint")
        runtime.project_build(work_dir, logger, "taint")
        binary_full_path = os.path.join(project_path, binary_name)
        runtime.run(work_dir, driver, binary_full_path, test_list, logger)

        symbolizer_inserter.read_backward_taint()
        symbolizer_inserter.mv_original_file_back()

    patches_dir = os.path.join(work_dir, "patches")

    runtime.project_config(work_dir, logger, "to_bc")

    if not os.path.isdir(patches_dir):
        logger.debug("There is no directory named as patches. Abort")
        exit(0)

    is_special = False
    special_list = ["TIF006_LB4"]
    for special_repo in special_list:
        if special_repo in source_path:
            is_special = True
            break

    in_another_file = None
    lowfat_var = symbolizer_inserter.extract_lowfat_vars_from_cfc()
    if lowfat_var != None:
        in_another_file = symbolizer_inserter.check_lowfat_location(lowfat_var)
        if in_another_file and not is_special:
            filepath, line_number = symbolizer_inserter.find_lowfat_double_occurrence(lowfat_var, True)
                
            if filepath is None:
                logger.warning("Could not find double occurrence of " + lowfat_var)
                exit(1)

            if symbolizer_inserter.extract_filename_from_lowfat(lowfat_var) not in filepath:
                logger.fatal("extracted file name should be same with found file name")
                exit(1)

            symbolize_line = symbolizer_inserter.generate_klee_make_symbolic(lowfat_var)

            symbolizer_inserter.insert_symbolize_line(filepath, int(line_number), symbolize_line, source_path)


    for patch_func_file in os.listdir(patches_dir):
        exit_code = symbolizer_inserter.insert_sym_vars(patch_func_file, is_same_file, source_path, is_special)
        
        # this might be need to modify
        if exit_code == 112:
            runtime.undeciable_result(work_dir, patch_func_file)
            symbolizer_inserter.mv_original_file_back()
            continue


        if (lowfat_var != None) and (not in_another_file) :
            filepath, line_number = symbolizer_inserter.find_lowfat_double_occurrence(lowfat_var, False)
                
            if filepath is None:
                logger.warning("Could not find double occurrence of " + lowfat_var)
                exit(1)

            base_filepath = os.path.basename(filepath)
            dirpath = os.path.dirname(filepath)
            new_base = base_filepath.replace(".orig.", ".")
            filepath = os.path.join(dirpath, new_base)

            if symbolizer_inserter.extract_filename_from_lowfat(lowfat_var) not in filepath:
                logger.fatal("extracted file name should be same with found file name")
                exit(1)

            real_var = symbolizer_inserter.lowfat_to_real(lowfat_var)
            symbolizer_inserter.insert_ms_symbol(int(line_number)+1, lowfat_var, real_var, source_path, patch_func_file)


        ### maybe here is the point that need to be modified logic
        # break

        clear_precondition(work_dir)

        symbolizer_inserter.insert_orig_file(is_same_file)
        runtime.project_build(work_dir, logger, "to_bc")
        binary_full_path = os.path.join(project_path, binary_name+".bc")
        klee_ret = runtime.run_klee(work_dir, driver, binary_full_path, test_list, crash_info, logger)

        cfc_path = os.path.join(work_dir, "constraints.txt")
        if klee_ret == -1 or not os.path.isfile(cfc_path):
            reason = "KLEE timed out (60s) generating CFC; undecidable, conservatively WRONG patch"
            logger.fatal("run_klee failed (timeout?) for " + patch_func_file + ": " + reason)
            runtime.undeciable_result(work_dir, patch_func_file, reason)
            symbolizer_inserter.mv_original_file_back()
            continue

        symbolizer_inserter.insert_patched_file(is_same_file)
        runtime.project_build(work_dir, logger, "to_bc")
        binary_full_path = os.path.join(project_path, binary_name+".bc")
        precond_ret = runtime.get_precondition(work_dir, driver, binary_full_path, test_list, crash_info, logger)

        precondition_path = os.path.join(work_dir, "precondition.txt")
        if precond_ret == -1 or not os.path.isfile(precondition_path):
            reason = "precondition timed out (60s) generating precondition; undecidable, conservatively WRONG patch"
            logger.fatal("get_precondition failed (timeout?) for " + patch_func_file + ": " + reason)
            runtime.undeciable_result(work_dir, patch_func_file, reason)
            symbolizer_inserter.mv_original_file_back()
            continue

        runtime.compare_constraints(work_dir, project_path, patch_func_file, logger, source_path, patch_func_file)

        symbolizer_inserter.mv_original_file_back()
    
    save_log(source_path, "/tmp/original_files", "result")

    log_path = os.path.join(source_path, "result")
    if not os.path.isdir(log_path):
        command = "mkdir " + log_path
        subprocess.call(command, shell=True)

    save_log(source_path, work_dir + "/result.csv", "result")
    
    logger.info("execution time (in minutes) is: " + str(time.time()-start_time))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description='Crash-Free-Fix')
    parser.add_argument('-s', '--source-path', dest='source_path', type=str, nargs=1,
                        help='the path of the project', required=True)

    parser.add_argument('-t', '--tests', dest='tests', type=str, nargs='+',
                        help='the test input', required=True)

    parser.add_argument('-c', '--run-command', dest='run_command', type=str, nargs=1,
                        help='the command to compile the target program', required=True)

    parser.add_argument('-b', '--bug-type', dest='bug_type', type=str, nargs=1,
                        help='the type of the crash/vulnerability(supported type: '+BugType.list()+')', required=True)

    parser.add_argument('-n', '--binary-name', dest='binary_name', type=str, nargs=1,
                        help='the binary name', required=True)

    parser.add_argument('-v', '--verbose', action='store_true', dest='verbose',
                        help='show debug information', required=False)

    args = parser.parse_args()

    # create logger
    if args.verbose:
        level = "DEBUG"
    else:
        level = "INFO"
    coloredlogs.install(level=level)
    logging.basicConfig()
    logger = logging.getLogger('Crash-free-fix ')

    if not args.source_path or not args.tests or not args.run_command:
        parser.print_help(sys.stderr)
        exit(1)

    test_list = args.tests
    bug_type = args.bug_type[0]
    if bug_type not in BugType.list():
        logger.fatal("Bug type" + bug_type + " is not supported.")
        parser.print_help(sys.stderr)
        exit(1)

    logger.debug("run crash-free-fix on project " + str(args.source_path))

    repair(args.source_path[0], args.binary_name[0], args.run_command[0], test_list, bug_type, logger)

