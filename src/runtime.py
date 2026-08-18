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


import subprocess
import os
import json
import re
import csv

def require(work_dir, logger):
    require_path = os.path.join(work_dir, "require.sh")
    if os.path.isfile(require_path):
        logger.info("found require.sh, executing...")
        try:
            subprocess.check_output("./require.sh &> /dev/null", cwd=work_dir, shell=True)
            logger.info("successfully executed require.sh")
        except subprocess.CalledProcessError:
            logger.fatal("require.sh execution failed")
            exit(1)
    else:
        logger.debug("require.sh not found, skipping")


def replace(work_dir, logger):
    replace_path = os.path.join(work_dir, "replace.sh")
    if os.path.isfile(replace_path):
        logger.info("found replace.sh, executing...")
        try:
            subprocess.check_output("./replace.sh &> /dev/null", cwd=work_dir, shell=True)
            logger.info("successfully executed replace.sh")
        except subprocess.CalledProcessError:
            logger.fatal("replace.sh execution failed")
            exit(1)
    else:
        logger.debug("replace.sh not found, skipping")


def project_config(work_dir, logger, build_type="to_bc"):
    command = "./project_config.sh " + build_type + " &> /dev/null"
    logger.debug("compile command: " + command)
    try:
        subprocess.check_output(command, cwd=work_dir, shell=True)
    except subprocess.CalledProcessError as e:
        logger.fatal("config error, command line: " + command)
        exit(1)

    logger.info("successfully config project")


def project_build(work_dir, logger, build_type="to_bc"):
    # current_dir = os.path.dirname(os.path.realpath(__file__))
    # klee_include = os.path.join(current_dir, "klee", "include")
    # CFLAGS = "-I" + klee_include + " -emit-llvm -c -g -O0 -Xclang -disable-O0-optnone"
    # command = "CC="+CC+" CFLAGS=\'"+CFLAGS+"\' " + compile_command
    command = "./project_build.sh " + build_type + " &> /dev/null"
    logger.debug("compile command: " + command)
    try:
        subprocess.check_output(command, cwd=work_dir, shell=True)
    except subprocess.CalledProcessError as e:
        logger.fatal("compile error, command line: " + command)
        exit(1)

    logger.info("clang successfully generate bc file")


def run_mem2reg(work_dir, logger, binary_name):
    binary_full_path = os.path.join(work_dir, binary_name+".bc")
    command = "opt -S -mem2reg " + binary_full_path + " > " + binary_full_path+".ll"
    command2 = "llvm-as " + binary_full_path+".ll" + " -o " + binary_full_path
    logger.debug("mem2reg command: " + command)
    try:
        subprocess.check_output(command, cwd=work_dir, shell=True)
        subprocess.check_output(command2, cwd=work_dir, shell=True)
    except subprocess.CalledProcessError as e:
        logger.fatal("run mem2reg failed, command line: " + command)
        exit(1)

    logger.info("successfully run mem2reg")


def compile_llvm6(work_dir, binary_name, logger):
    command = "./project_compile.sh " + binary_name + ".bc " + binary_name + " > /dev/null"
    logger.debug("compile command: " + command)
    try:
        subprocess.check_output(command, cwd=work_dir, shell=True)
    except subprocess.CalledProcessError as e:
        logger.fatal("compile error, command line: " + command)
        exit(1)

    logger.info("clang successfully compile project")

    return binary_name


def run(work_dir, driver, binary_full_path, test_list, logger):
    # TODO: assume the first test is the failing test
    stderr_path = os.path.join(work_dir, "run_stderr.log")
    command = "./" + driver + " " + binary_full_path + " " + test_list[0] + " 1> /dev/null 2> " + stderr_path
    logger.debug("run command: " + command)
    try:
        result = subprocess.check_output(command, cwd=work_dir, shell=True)
    except subprocess.CalledProcessError as e:
        logger.fatal("run " + command + " failed")

    logger.info("successfully run " + command)

    return result


def run_klee(work_dir, driver, binary_full_path, test_list, crash_info, logger, fix_loc=None):
    crash_loc = crash_info.file_name + ":" + str(crash_info.line_no)
    
    command = "./klee-" + driver + " " + binary_full_path + " " + test_list[0] + " " + crash_loc + " " + " 2> /dev/null"
    logger.debug("run command: " + command)
    try:
        result = subprocess.check_output(command, cwd=work_dir, shell=True)
    except subprocess.CalledProcessError as e:
        logger.fatal("run " + command + " failed")
        result = -1
        # exit(1)

    logger.info("successfully run " + command)

    return result

def get_precondition(work_dir, driver, binary_full_path, test_list, crash_info, logger, fix_loc=None):
    crash_loc = crash_info.file_name + ":" + str(crash_info.line_no)
    
    command = "./precondition" + " " + binary_full_path + " " + test_list[0] + " " + crash_loc + " " + " 2> /dev/null"
    logger.debug("run command: " + command)
    try:
        result = subprocess.check_output(command, cwd=work_dir, shell=True)
    except subprocess.CalledProcessError as e:
        logger.fatal("run " + command + " failed")
        result = -1
        # exit(1)

    logger.info("successfully run " + command)

    return result

def load_json(work_dir, logger):

    _re = re.compile(r'\$\{([A-Za-z0-9_]+)\}')

    mapping = {
        "WORK_DIR": work_dir
    }

    def _sub_in_str(s):
        def repl(m):
            key = m.group(1)
            return str(mapping.get(key, m.group(0)))
        return _re.sub(repl, s)

    def _walk(o):
        if isinstance(o, dict):
            return dict((k, _walk(v)) for k, v in o.iteritems())
        elif isinstance(o, list):
            return [_walk(v) for v in o]
        elif isinstance(o, basestring):
            return _sub_in_str(o)
        else:
            return o
    
    json_path = os.path.join(work_dir, "patch_info.json")
    with open(json_path, 'r') as f:
        data = _walk(json.load(f))
        
    logger.info("successfully load patch_info.json")

    return data


def apply_patch(work_dir, to_be_patched, patch_func_file, logger):
    
    command = "./patcher.sh " + to_be_patched + " ./patches/" + patch_func_file + " &> /dev/null"
    logger.debug("run command: " + command)
    try:
        result = subprocess.check_output(command, cwd=work_dir, shell=True)
    except subprocess.CalledProcessError as e:
        logger.fatal("run " + command + " failed")

    logger.info("successfully run " + command)

    return result

def compare_constraints(work_dir, project_dir, patchID, logger, source_path, patch_func_file):
    cur_dir = os.path.dirname(os.path.abspath(__file__))
    z3_compare = os.path.join(cur_dir, "subset_check.py")
    
    cfc_path = os.path.join(work_dir, "constraints.txt")
    precondition_path = os.path.join(work_dir, "precondition.txt")

    # TODO : must be fixed
    result_path = os.path.join(work_dir, "result.csv")

    command = z3_compare + \
                " --cfc " + cfc_path + \
                " --precondition " + precondition_path + \
                " --out " + result_path + \
                " --patchID " + patchID
                #" --treat-cfc-as-implies" + \
                #" --auto-project-from-cfc" + \

    logger.debug("run command: " + command)
    
    try:
        result = subprocess.check_output(command, cwd=work_dir, shell=True)
    except subprocess.CalledProcessError as e:
        logger.fatal("run " + command + " failed")
        result = -1

    logger.info("successfully run " + command)

    copy_log(source_path, cfc_path, "result/"+patch_func_file)
    copy_log(source_path, precondition_path, "result/"+patch_func_file)


    return result

def undeciable_result(work_dir, patch_func_file, reason=None):
    result_path = os.path.join(work_dir, "result.csv")
    write_header = not os.path.exists(result_path)
    mode = 'wb' if write_header else 'ab'

    note = reason if reason else ""
    row = [patch_func_file, "", "", "undeciable", "undeciable",
           "undecidable", note, ""]

    with open(result_path, mode) as f:
        writer = csv.writer(f)
        if write_header:
            headers = ["", "cfc_path", "precondition_path",
                       "CFC_subset_Precondition(antecedent)",
                       "Precondition(antecedent)_subset_CFC",
                       "Equal",
                       "model_for(CFC N Precondition(antecedent))",
                       "model_for(Precondition(antecedent) N CFC)"]
            writer.writerow(headers)
        writer.writerow(row)

    
def copy_log(source_path, file_path, logs):
    log_path = os.path.join(source_path, logs)

    if not os.path.isdir(log_path):
        command = "mkdir " + log_path
        subprocess.call(command, shell=True)

    command = "cp " + " " + file_path + " " + log_path
    subprocess.call(command, shell=True)
    

