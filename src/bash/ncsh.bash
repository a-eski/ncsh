# ncsh-bash: ncsh's line editor (ghost text autocompletions from ncsh history), ncsh history, and z for bash.
#
# Load it at the end of ~/.bashrc:
#     eval "$(ncsh-bash init bash)"
#
# Options, set before the eval line:
#     NCSH_BASH_NO_READLINE=1  only add z, keep bash's own line editor.
# At runtime:
#     NCSH_BASH_DISABLE=1      switch back to bash's own line editor (unset it to switch back to ncsh's).
#
# How it works: bash's line editor (readline) can't draw ghost text, so instead of letting bash read commands, a
# read/eval loop runs inside PROMPT_COMMAND. Each command is read by `ncsh-bash readline` (ncsh's line editor) and
# evaluated by bash at the top level, so cd, variables, functions, aliases, and jobs all behave like normal bash.
#
# __ncsh_bash_bin is set by `ncsh-bash init` to the absolute path of the ncsh-bash binary.

# z: ncsh-bash picks the directory, bash changes to it (a child process can't change bash's working directory).
z() {
    case ${1-} in
        print|count|add|rm|remove)
            command "$__ncsh_bash_bin" z "$@"
            return
            ;;
    esac
    local __ncsh_bash_dir
    __ncsh_bash_dir=$(command "$__ncsh_bash_bin" z "$@") || return
    [[ -n $__ncsh_bash_dir ]] && CDPATH= builtin cd -- "$__ncsh_bash_dir"
}

if [[ $- == *i* && -z ${NCSH_BASH_NO_READLINE-} && -z ${__ncsh_bash_loaded-} ]] &&
    (( BASH_VERSINFO[0] > 4 || (BASH_VERSINFO[0] == 4 && BASH_VERSINFO[1] >= 4) )); then

__ncsh_bash_loaded=1

__ncsh_bash_ret() { return "${1:-0}"; }

__ncsh_bash_enter() {
    # run the other PROMPT_COMMANDs (yours, a prompt theme's, the terminal's) after each command
    local pc
    __ncsh_bash_other_pc=
    for pc in "${PROMPT_COMMAND[@]}"; do
        pc=${pc//"$__ncsh_bash_hook"/}
        [[ -n ${pc//[[:space:];]/} ]] && __ncsh_bash_other_pc+=$pc$'\n'
    done

    # Ctrl-C while a command runs: make sure bash keeps running the loop instead of aborting PROMPT_COMMAND.
    # a trap of yours does that too
    [[ -n $(trap -p INT) ]] || trap "$__ncsh_bash_int_trap" INT
}

__ncsh_bash_int_trap=': ncsh-bash'

__ncsh_bash_leave() {
    [[ $(trap -p INT) == "trap -- '$__ncsh_bash_int_trap' SIGINT" ]] && trap - INT
}

# bash prints the number and process id of a background job, like [1] 1234, only when its own prompt read the command.
# $1: status of the last command
__ncsh_bash_bg=${!-}
__ncsh_bash_known_jobs=' '
__ncsh_bash_new_jobs() {
    # 148: a job was stopped with Ctrl-Z, it isn't new when bg starts it
    [[ ${!-} == "$__ncsh_bash_bg" && ${1-} != 148 ]] && return
    local list
    list=$(builtin jobs -l)
    list=$(__ncsh_bash_list_jobs "$list" "${!-}") # its own process: BASH_REMATCH stays yours
    __ncsh_bash_known_jobs=${list%%$'\n'*}
    [[ ${!-} != "$__ncsh_bash_bg" && $list == *$'\n'* ]] && printf '%s\n' "${list#*$'\n'}" >&2
    __ncsh_bash_bg=${!-}
}

# prints the process ids of all jobs on the first line, then a line for each new one.
# $1: output of jobs -l, a job is "[1]+ 1234 Running   COMMAND" and "     1235   | COMMAND" for the rest of a pipeline
# (with its own state after the process id when that's another one)
__ncsh_bash_list_jobs() {
    local line pids=' ' new= i
    local -a numbers=() last=() states=()
    while IFS= read -r line; do
        if [[ $line =~ ^\[([0-9]+)\][-+\ ]\ *([0-9]+)\ ([A-Za-z]+) ]]; then
            numbers+=("${BASH_REMATCH[1]}")
            last+=("${BASH_REMATCH[2]}")
            states+=("${BASH_REMATCH[3]}")
        elif [[ ${#last[@]} -gt 0 && $line =~ ^\ +([0-9]+)\ +([A-Za-z]*).*\| ]]; then
            last[${#last[@]}-1]=${BASH_REMATCH[1]}
            [[ -n ${BASH_REMATCH[2]} ]] && states[${#states[@]}-1]=${BASH_REMATCH[2]}
        fi
    done <<<"$1"
    for i in "${!last[@]}"; do
        pids+="${last[i]} "
        if [[ $__ncsh_bash_known_jobs != *" ${last[i]} "* && ( ${states[i]} == Running || ${last[i]} == "$2" ) ]]; then
            new+=$'\n'"[${numbers[i]}] ${last[i]}"
        fi
    done
    printf '%s%s' "$pids" "$new"
}

# read a command into __ncsh_bash_line. returns 1 to stop the loop.
__ncsh_bash_read() {
    __ncsh_bash_line=
    if [[ -n ${NCSH_BASH_DISABLE-} ]]; then
        __ncsh_bash_stop=1
        return 1
    fi

    __ncsh_bash_new_jobs "$__ncsh_bash_status"

    # bash only reports job status changes at its own prompt, which doesn't run while the loop does.
    # foreground jobs are marked as reported after each command, so this shows background and stopped jobs.
    # after Ctrl-C, marking them may have been skipped, don't show the interrupted foreground job.
    if (( __ncsh_bash_status == 130 )); then
        builtin jobs -n >/dev/null 2>&1
    else
        builtin jobs -n
    fi

    local rc
    __ncsh_bash_ret "$__ncsh_bash_status" # $? in the prompt
    __ncsh_bash_ps1=${PS1@P}
    __ncsh_bash_line=$(
        NCSH_BASH_CMDS=$(compgen -A function -A alias -A builtin -A keyword) \
        NCSH_BASH_PATH=$BASH \
        NCSH_BASH_HISTEXPAND=${-//[^H]/} \
        command "$__ncsh_bash_bin" readline --ps2 "${PS2@P}" -- "$__ncsh_bash_ps1"
    )
    rc=$?
    case $rc in
        0) ;;
        130) # Ctrl-C at the prompt
            __ncsh_bash_status=130
            __ncsh_bash_line=
            return 0
            ;;
        1) # Ctrl-D on an empty line
            if [[ -n ${IGNOREEOF+set} ]]; then
                printf 'Use "exit" to leave the shell.\n'
                return 0
            fi
            builtin exit "$__ncsh_bash_status"
            ;;
        *)
            printf 'ncsh-bash: line editor failed (exit status %s), switching to bash'\''s line editor.\n' "$rc" >&2
            NCSH_BASH_DISABLE=1
            __ncsh_bash_stop=1
            return 1
            ;;
    esac

    [[ -z ${__ncsh_bash_line//[[:space:]]/} ]] && return 0

    # history expansion (!!, !$, ...) is normally done by bash's line editor
    if [[ $- == *H* && $__ncsh_bash_line == *'!'* ]]; then
        local expanded
        if ! expanded=$(builtin history -p -- "$__ncsh_bash_line" 2>&1); then
            printf '%s\n' "$expanded" >&2
            __ncsh_bash_status=1
            __ncsh_bash_line=
            return 0
        fi
        if [[ $expanded != "$__ncsh_bash_line" ]]; then
            printf '%s\n' "$expanded"
            __ncsh_bash_line=$expanded
        fi
        # ncsh-bash readline leaves lines with ! out of ncsh history, add the expanded line instead
        : "$(command "$__ncsh_bash_bin" history add -- "$__ncsh_bash_line")" # command substitution: not a job
    fi

    if ! [[ $__ncsh_bash_line == [[:space:]]* && ( ${HISTCONTROL-} == *ignorespace* || ${HISTCONTROL-} == *ignoreboth* ) ]]; then
        builtin history -s -- "$__ncsh_bash_line"
        # bash doesn't save it when the terminal is closed while the loop runs
        [[ -n ${HISTFILE-} ]] && builtin history -a 2>/dev/null
    fi

    [[ -n ${PS0-} ]] && printf '%s' "${PS0@P}"
    return 0
}

# The loop runs from PROMPT_COMMAND at the top level, not in a function, so commands behave as if typed at a normal
# bash prompt (declare makes globals, not locals).
#
# Ctrl-C, Ctrl-Z, and typing break can end the while loop while a command runs. Unless the loop was stopped on
# purpose (__ncsh_bash_stop), it starts itself again so bash's own prompt isn't shown. After Ctrl-C bash also skips
# the first commands after the loop, so the status of the last command is worked out with assignments only:
# __ncsh_bash_ran is set while a command runs and __ncsh_bash_last is cleared before it, if the loop is entered again
# with __ncsh_bash_ran set and __ncsh_bash_last still empty, the command was interrupted.
__ncsh_bash_loop='
__ncsh_bash_entry_status=$?
__ncsh_bash_interrupted=${__ncsh_bash_ran:+${__ncsh_bash_last:-130}}
__ncsh_bash_status=${__ncsh_bash_interrupted:-$__ncsh_bash_entry_status}
__ncsh_bash_ran=
__ncsh_bash_stop=
if [[ -z ${NCSH_BASH_DISABLE-} && -t 0 && -t 1 ]]; then
    __ncsh_bash_enter
    while
        __ncsh_bash_last=$?
        __ncsh_bash_ran_status=${__ncsh_bash_ran:+$__ncsh_bash_last}
        __ncsh_bash_status=${__ncsh_bash_ran_status:-$__ncsh_bash_status}
        __ncsh_bash_ran=
        if [[ -n $__ncsh_bash_ran_status ]]; then
            __ncsh_bash_new_jobs "$__ncsh_bash_ran_status"
            # bash would not report finished foreground jobs, mark them as reported
            builtin jobs -n >/dev/null 2>&1
            if [[ -n $__ncsh_bash_other_pc ]]; then
                __ncsh_bash_ret "$__ncsh_bash_status"
                eval -- "$__ncsh_bash_other_pc"
                # programs they ran, like zoxide after cd
                builtin jobs -n >/dev/null 2>&1
                __ncsh_bash_new_jobs 2>/dev/null
            fi
        fi
        __ncsh_bash_read
    do
        [[ -z $__ncsh_bash_line ]] && continue
        builtin jobs -n # background jobs that finished while the prompt was shown
        __ncsh_bash_ran=1
        __ncsh_bash_last=
        __ncsh_bash_ret "$__ncsh_bash_status"
        eval -- "$__ncsh_bash_line"
    done
    __ncsh_bash_last=$?
    __ncsh_bash_leave
    if [[ -z $__ncsh_bash_stop ]]; then
        printf "\n"
        eval -- "$__ncsh_bash_loop"
    fi
fi
__ncsh_bash_ret "$__ncsh_bash_status"'

__ncsh_bash_hook='eval -- "$__ncsh_bash_loop"'

# the loop has to be the last PROMPT_COMMAND
if [[ $(declare -p PROMPT_COMMAND 2>/dev/null) == "declare -a"* ]]; then
    PROMPT_COMMAND+=("$__ncsh_bash_hook")
else
    PROMPT_COMMAND=${PROMPT_COMMAND:+$PROMPT_COMMAND$'\n'}$__ncsh_bash_hook
fi

fi
