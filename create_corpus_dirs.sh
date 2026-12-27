#!/bin/env bash

create_dir_if_not_exists() {
    if [ ! -d "$1" ]; then
        mkdir "$1"
    fi
}

create_dir_if_not_exists "LEXER_CORPUS"
create_dir_if_not_exists "HISTORY_CORPUS"
create_dir_if_not_exists "Z_CORPUS"
create_dir_if_not_exists "Z_ADD_CORPUS"
create_dir_if_not_exists "AUTOCOMPLETIONS_CORPUS"
create_dir_if_not_exists "INTERPRETER_CORPUS" # used by fuzz_parse
# new corpora go under tests/fuzz/corpus: the acceptance tests count the entries in the repository root
mkdir -p "tests/fuzz/corpus/ncsh_bash" "tests/fuzz/corpus/expand" "tests/fuzz/corpus/vm_math" "tests/fuzz/corpus/conf" "tests/fuzz/corpus/script"
