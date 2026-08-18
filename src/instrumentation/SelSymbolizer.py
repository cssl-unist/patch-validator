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

from Global import *
import subprocess
from instrumentation_utils import *
import os
from runtime import *
import re


class SymbolizerInserter:
    def __init__(self, project_dir, logger, crash_info, work_dir):
        self.logger = logger
        self.project_dir = project_dir
        self.crash_info = crash_info
        self.copied_files = {}
        self.file_index = 0
        self.cur_dir = os.path.dirname(os.path.abspath(__file__))

        self.work_dir = work_dir

        self.patched_file = ""
        self.patched_func_name = ""

        self.crash_file = ""

        self.tail_c = ""
        self.tail_p = ""

        self.desig_vars = ""

    def compare_and_store(self):
        
        self.crash_file = os.path.join(self.project_dir, self.crash_info.file_path, self.crash_info.file_name)

        json_data = load_json(self.work_dir, self.logger)

        
        # CHECK : assign by paring json
        self.patched_file = json_data["patched_file"]
        self.patched_file = os.path.join(self.project_dir, self.patched_file)
        self.patched_func_name = json_data["patched_func_name"]

        self.tail_c = json_data["tail_c"]
        self.tail_p = json_data["tail_p"]

        if self.crash_file == self.patched_file:
            self.save_original_file(self.crash_file)
            return True

        else:
            self.save_original_file(self.crash_file)
            self.save_original_file(self.patched_file)
            return False


    # helper function for taint analysis
    def compare_function(self):
        return self.crash_info.function_name == self.patched_func_name


    def insert_taint_info(self):
        crash_line_no = self.crash_info.get_line_no() - 2
        cfc = self.crash_info.get_cfc()

        build_dir = os.path.join(self.project_dir, "klee")

        instrumenter = os.path.join(self.cur_dir, "pv_instrument")

        extra_file_flag = ""
        if self.crash_file != self.patched_file:
            extra_file_flag = " --unit=" + self.patched_file + ":\"" + self.tail_p + \
                                " -resource-dir=/usr/lib/llvm-6.0/lib/clang/6.0.0\""
            

        command = instrumenter + \
                  " --patched-func=" + self.patched_func_name + \
                  " --report-site=" + self.crash_info.file_name +":"+ str(crash_line_no) + \
                  " --cfc=\"" + cfc + "\"" + \
                  " --unit=" + self.crash_file + ":\"" + self.tail_c + " -resource-dir=/usr/lib/llvm-6.0/lib/clang/6.0.0\"" + \
                  extra_file_flag

        self.logger.debug("insert taint analysis command: " + command)
        try:
            subprocess.check_output(command, cwd=self.project_dir, shell=True)
        except subprocess.CalledProcessError as e:
            self.logger.fatal("error, command line: " + command)
            exit(1)

    def read_backward_taint(self):
        backward_taint_path = "/tmp/backward_taint.txt"
        
        if os.path.exists(backward_taint_path):
            with open(backward_taint_path, "r") as f :
                self.desig_vars = f.read().strip()


    def insert_orig_file(self, is_same):
        orig_crash_file, patched_crash_file = self.make_crash_variants(self.crash_file)
        orig_ext_file, patched_ext_file = self.make_crash_variants(self.patched_file)
        # is_same = compare_and_store()

        cp_command_c = "cp " + orig_crash_file + " " + self.crash_file
        self.logger.debug("insert orig crash file back: " + cp_command_c)
        subprocess.check_output(cp_command_c, shell=True)
        
        if not is_same:
            cp_command_p = "cp " + orig_ext_file + " " + self.patched_file
            self.logger.debug("insert orig to be patched file back: " + cp_command_p)
            subprocess.check_output(cp_command_p, shell=True)
    
    def insert_patched_file(self, is_same):
        orig_crash_file, patched_crash_file = self.make_crash_variants(self.crash_file)
        orig_ext_file, patched_ext_file = self.make_crash_variants(self.patched_file)
        # is_same = compare_and_store()

        cp_command_c = "cp " + patched_crash_file + " " + self.crash_file
        self.logger.debug("insert patched crash file back: " + cp_command_c)
        subprocess.check_output(cp_command_c, shell=True)
        
        if not is_same:
            cp_command_p = "cp " + patched_ext_file + " " + self.patched_file
            self.logger.debug("insert patched file back: " + cp_command_p)
            subprocess.check_output(cp_command_p, shell=True)

    def insert_sym_vars(self, patch_func_file, is_same, source_path, is_special):

        crash_line_no = self.crash_info.get_line_no() - 2
        cfc = self.crash_info.get_cfc()

        orig_crash_file, patched_crash_file = self.make_crash_variants(self.crash_file)
        orig_ext_file, patched_ext_file = self.make_crash_variants(self.patched_file)
        # is_same = compare_and_store()

        cp_command_orig = "cp " + self.crash_file + " " + orig_crash_file
        cp_command_patched = "cp " + self.crash_file + " " + patched_crash_file

        self.logger.debug("generate orig crash file command: " + cp_command_orig)
        subprocess.check_output(cp_command_orig, shell=True)

        self.logger.debug("generate patched crash file command: " + cp_command_patched)
        subprocess.check_output(cp_command_patched, shell=True)
        
        if not is_same :
            cp_command_orig_p = "cp " + self.patched_file + " " + orig_ext_file
            cp_command_patched_p = "cp " + self.patched_file + " " + patched_ext_file

            self.logger.debug("generate to be patched file command: " + cp_command_orig_p)
            subprocess.check_output(cp_command_orig_p, shell=True)

            self.logger.debug("generate patched file command: " + cp_command_patched_p)
            subprocess.check_output(cp_command_patched_p, shell=True)

        if not os.path.exists(patched_ext_file):
            exit(0)
        
        ### CHECK : apply patch
        apply_patch(self.work_dir, patched_ext_file, patch_func_file, self.logger)
        
        self.insert_cfc(crash_line_no, cfc, self.crash_file)
        ### DEBUG
        # exit(0)
    
        inserter = os.path.join(self.cur_dir, "select_symbolize")
            
        # orig_ext_file, patched_ext_file = make_crash_variants(self.patched_file)
            
        base_arg = ""
        if self.crash_info.get_base_name() != "":
            base_arg = " --base=" + self.crash_info.get_base_name()

        desig_vars = ""
        if self.crash_info.function_name != self.patched_func_name :
            if self.desig_vars == "" :
                self.logger.fatal("crash function and patched function are different, but there is no designated variable.")
                exit(1)
            else :
                desig_vars = " --designated-vars=\"" + self.desig_vars + "\""

        
        pattern = r'LOWFAT_[A-Z_]+__[a-zA-Z0-9_]+__[a-zA-Z0-9_]+'
        lowfat_vars_in_cfc = re.findall(pattern, cfc)

        lowfat_var_arg = ""
        if is_special and len(lowfat_vars_in_cfc) == 1:
            lowfat_var = lowfat_vars_in_cfc[0]
            var_file = self.extract_filename_from_lowfat(lowfat_var)
            if var_file:
                current_base = os.path.splitext(os.path.basename(self.crash_file))[0].replace('-', '_')
                var_base = os.path.splitext(var_file)[0].replace('-', '_')

                if var_base != current_base:
                    lowfat_var_arg = " --lowfat-var=\"" + lowfat_var + "\"" 


        command = inserter + " " + orig_ext_file + \
                  " " + patched_ext_file + \
                  " --mission=symbolize" + \
                  " --func-name=" + self.patched_func_name + \
                  base_arg + desig_vars + lowfat_var_arg + \
                  " --extra-args=\"-resource-dir=/usr/lib/llvm-6.0/lib/clang/6.0.0 " + \
                  self.tail_p + "\"" #+ " &> /dev/null"

        self.logger.debug("insert symbolic variable command: " + command)

        p = subprocess.Popen(command, cwd=self.project_dir, shell=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        out, err = p.communicate()
        
        self.insert_header(orig_crash_file)
        self.insert_header(patched_crash_file)

        copy_log(source_path, orig_crash_file, "result/" + patch_func_file)
        copy_log(source_path, patched_crash_file, "result/" + patch_func_file)

        if not is_same:
            self.insert_header(orig_ext_file)
            self.insert_header(patched_ext_file)

            copy_log(source_path, orig_ext_file, "result/" + patch_func_file)
            copy_log(source_path, patched_ext_file, "result/" + patch_func_file)
        
        # self.logger.debug("symbolizer return code : " + res.returncode)
        self.logger.debug("symbolizer return code : " + str(p.returncode))

        return p.returncode


    def insert_cfc(self, crash_line_no, cfc, crash_file):

        # Extract LOWFAT variable from CFC (maximum 1)
        # pattern = r'LOWFAT_[A-Z_]+__[a-zA-Z0-9_]+__[a-zA-Z0-9_]+__\d+'
        pattern = r'LOWFAT_[A-Z_]+__[a-zA-Z0-9_]+__[a-zA-Z0-9_]+'
        lowfat_vars_in_cfc = re.findall(pattern, cfc)

        lowfat_var_arg = ""
        if len(lowfat_vars_in_cfc) == 1:
            # print("kvvak test")
            lowfat_var = lowfat_vars_in_cfc[0]
            var_file = self.extract_filename_from_lowfat(lowfat_var)
            if var_file:
                current_base = os.path.splitext(os.path.basename(crash_file))[0].replace('-', '_')
                var_base = os.path.splitext(var_file)[0].replace('-', '_')

                if var_base != current_base:
                    lowfat_var_arg = " --lowfat-var=\"" + lowfat_var + "\""

        inserter = os.path.join(self.cur_dir, "select_symbolize")

        base_arg = ""
        if self.crash_info.get_base_name() != "":
            base_arg = " --base=" + self.crash_info.get_base_name()

        orig_crash_file, patched_crash_file = self.make_crash_variants(crash_file)

        command = inserter + " " + orig_crash_file + \
                  " " + patched_crash_file + \
                  " --mission=cfc" + \
                  " --loc=" + str(crash_line_no) + \
                  " --assume=\"" + cfc + "\"" + base_arg + lowfat_var_arg + \
                  " --extra-args=\"-resource-dir=/usr/lib/llvm-6.0/lib/clang/6.0.0 " + \
                  self.tail_c + "\"" + \
                  " &> /dev/null"

        self.logger.debug("insert klee assume/assert command: " + command)
        try:
            subprocess.check_output(command, cwd=self.project_dir, shell=True)
        except subprocess.CalledProcessError as e:
            self.logger.fatal("error, command line: " + command)
            exit(1)

    def insert_ms_symbol(self, target_line, lowfat_var, real_var, source_path, patch_func_file):

        inserter = os.path.join(self.cur_dir, "select_symbolize")

        basefile = self.extract_filename_from_lowfat(lowfat_var)

        target_file = None
        compile_tail = None
        if basefile in self.crash_file:
            target_file = self.crash_file
            compile_tail = self.tail_c
        elif basefile in self.patched_file:
            target_file = self.patched_file
            compile_tail = self.tail_p
        else:
            self.logger.fatal("Something goes wrong")
            exit(1)

        orig_target_file, patched_target_file = self.make_crash_variants(target_file)

        real_var_cli = ""
        if real_var != None:
            real_var_cli = " --real-var=\"" + real_var + "\""

        command = inserter + " " + orig_target_file + \
                  " " + patched_target_file + \
                  " --mission=ms_sym" + \
                  " --loc=" + str(target_line) + \
                  " --lowfat-var=\"" + lowfat_var + "\"" + real_var_cli + \
                  " --extra-args=\"-resource-dir=/usr/lib/llvm-6.0/lib/clang/6.0.0 " + \
                  compile_tail + "\"" + \
                  " &> /dev/null"

        self.logger.debug("insert klee assume/assert command: " + command)
        try:
            subprocess.check_output(command, cwd=self.project_dir, shell=True)
        except subprocess.CalledProcessError as e:
            self.logger.fatal("error, command line: " + command)
            exit(1)

        copy_log(source_path, orig_target_file, "result/" + patch_func_file)
        copy_log(source_path, patched_target_file, "result/" + patch_func_file)


    def insert_header(self, target_file):
        """ insert klee.h headers """
        with open(target_file, 'r+') as f:
            content = f.read()

            if "#include<klee/klee.h>" not in content:
                f.seek(0, 0)
                f.write("#include<klee/klee.h>\n" + content)

    def save_original_file(self, file_name):
        self.logger.debug("save original file " + file_name)
        target_dir = "/tmp/original_files/"
        if not os.path.isdir(target_dir):
            os.mkdir(target_dir)

        source_file = os.path.join(self.project_dir, file_name)
        target_file = os.path.join(target_dir, str(self.file_index))
        command = "cp " + source_file + " " + target_file
        subprocess.check_output(command, shell=True)

        self.copied_files[target_file] = source_file
        self.file_index += 1

    def mv_original_file_back(self):
        for target_file, source_file in self.copied_files.iteritems():
            command = "cp " + target_file + " " + source_file
            subprocess.check_output(command, shell=True)

        # command = "rm -rf /tmp/original_files/"
        # subprocess.check_output(command, shell=True)
    
    def tagged_variant(self, crash_file, tag):
        dirname = os.path.dirname(crash_file)
        basename = os.path.basename(crash_file)

        root, ext = os.path.splitext(basename)

        if ext:
            new_name = "%s.%s%s" % (root, tag, ext)
        else:
            new_name = "%s.%s" % (basename, tag)

        return os.path.join(dirname, new_name) if dirname else new_name

    def make_crash_variants(self, crash_file):
        orig_crash_file = self.tagged_variant(crash_file, "orig")
        patched_crash_file = self.tagged_variant(crash_file, "patched")
        return orig_crash_file, patched_crash_file


    def extract_filename_from_lowfat(self, lowfat_var):
        if not lowfat_var.startswith("LOWFAT_"):
            return None

        # Split by double underscore
        parts = lowfat_var.split("__")
        if len(parts) < 2:
            return None

        # The filename is the second part (after LOWFAT_GLOBAL_MS__)
        filename_base = parts[1]

        # Add .c extension (could also be .cpp, .cc, etc.)
        # Try multiple extensions
        for ext in [".c", ".cpp", ".cc", ".cxx"]:
            candidate = filename_base + ext

            # Check if this file exists in the project
            check_cmd = "find " + self.project_dir + " -name " + candidate
            try:
                result = subprocess.check_output(check_cmd, shell=True).strip()
                if result:
                    return candidate
            except subprocess.CalledProcessError:
                continue

        # If not found, just return the base name with .c extension
        return filename_base + ".c"

    def extract_lowfat_vars_from_cfc(self):
        cfc = self.crash_info.get_cfc()
        # lowfat_vars = []

        # Find all LOWFAT variables in the CFC using regex
        pattern = r'LOWFAT_[A-Z_]+__[a-zA-Z0-9_]+__[a-zA-Z0-9_]+'
        matches = re.findall(pattern, cfc)
        result_vars = list(set(matches))

        if not result_vars: 
            return None
        elif len(result_vars) == 1 :
            return result_vars[0]
        else:
            self.logger.fatal("Something is wrong. LOWFAT variable cannot be occured more than 2 in the CFC")
            exit(1) 

    def find_lowfat_double_occurrence(self, lowfat_var, another_file):
        grep_cmd = "grep -rn -I '" + lowfat_var + "' " + self.project_dir

        self.logger.debug("Finding double occurrence with: " + grep_cmd)

        try:
            result = subprocess.check_output(grep_cmd, shell=True)
            lines = result.strip().split('\n')
            # print("kvvak\n\n")
            # print(lines)
            # print("kvvak\n\n")

            for line in lines:
                # Format: filepath:line_number:content
                parts = line.split(':', 2)
                if len(parts) < 3:
                    continue

                filepath = parts[0]
                line_number = parts[1]
                content = parts[2]

                base_filename = os.path.basename(filepath)
                if not another_file and ".orig." not in base_filename :
                    continue

                # Check if the variable appears twice in the content
                count = content.count(lowfat_var)
                if count == 2:
                    self.logger.debug("Found double occurrence at " + filepath + ":" + line_number)
                    return (filepath, line_number)

        except subprocess.CalledProcessError as e:
            self.logger.debug("grep command failed: " + str(e))

        return (None, None)


    def check_lowfat_location(self, lowfat_var):
        crash_file_base = os.path.basename(self.crash_file)
        patched_file_base = os.path.basename(self.patched_file)

        extracted_filename = self.extract_filename_from_lowfat(lowfat_var)

        if not extracted_filename:
            self.logger.fatal("Could not extract filename from " + lowfat_var)
            exit(1)
            # continue

        self.logger.debug("Extracted filename: " + extracted_filename + " from " + lowfat_var)

        if extracted_filename != crash_file_base and extracted_filename != patched_file_base:
            return True
        else:
            return False

    def load_malloc_var_mapping(self):
        mapping_file = "/tmp/malloc_var_mapping.txt"
        mapping = {}

        if not os.path.exists(mapping_file):
            self.logger.debug("malloc_var_mapping.txt not found")
            return mapping

        with open(mapping_file, "r") as f:
            for line in f:
                line = line.strip()
                if not line or "->" not in line:
                    continue

                parts = line.split("->", 1)
                if len(parts) != 2:
                    continue

                lowfat_var = parts[0].strip()
                real_var = parts[1].strip()
                mapping[lowfat_var] = real_var

        self.logger.debug("Loaded " + str(len(mapping)) + " mappings from malloc_var_mapping.txt")
        return mapping

    def is_simple_variable(self, var_name):
        if 'sizeof(' in var_name:
            return False

        arithmetic_ops = [' + ', ' - ', ' * ', ' / ', ' % ']
        for op in arithmetic_ops:
            if op in var_name:
                return False

        return True

    def generate_klee_make_symbolic(self, lowfat_var):
        mapping = self.load_malloc_var_mapping()

        if lowfat_var not in mapping:
            self.logger.debug("No mapping found for " + lowfat_var)
            exit(1)
            # return None

        real_var = mapping[lowfat_var]
        self.logger.debug("Mapping: " + lowfat_var + " -> " + real_var)

        make_symbolic_str = ''
        
        if not self.is_simple_variable(real_var):
            make_symbolic_str = 'klee_make_symbolic(&' + lowfat_var + ', sizeof(' + lowfat_var + '), "' + lowfat_var + '");'
        else:
            make_symbolic_str = 'klee_make_symbolic(&' + lowfat_var + ', sizeof(' + lowfat_var + '), "' + lowfat_var + '"); ' + real_var + ' = ' + lowfat_var + ';'

        self.logger.debug("Generated: " + make_symbolic_str)
        return make_symbolic_str
    
    def lowfat_to_real(self, lowfat_var):
        mapping = self.load_malloc_var_mapping()

        if lowfat_var not in mapping:
            self.logger.debug("No mapping found for " + lowfat_var)
            exit(1)
            # return None

        real_var = mapping[lowfat_var]
        self.logger.debug("Mapping: " + lowfat_var + " -> " + real_var)

        if not self.is_simple_variable(real_var):
            return None

        return real_var

    def insert_symbolize_line(self, target_file, line_no, text, source_path):
        try:
            with open(target_file, 'r') as f:
                lines = f.readlines()
            
            if line_no < 1 or line_no > len(lines):
                return False

            text += '}'
            if not text.endswith('\n'):
                text += '\n'

            insert_idx = line_no
            lines.insert(insert_idx, text)
            lines.insert(insert_idx-1, '{')
            

            include_line = "#include <klee/klee.h>\n"
            lines.insert(0, include_line)

            with open(target_file, 'w') as f:
                f.writelines(lines)

            copy_log(source_path, target_file, "result")

            return True

        except Exception as e:
            self.logger.fatal("Cannot insert symbolize line")
            exit(1)

