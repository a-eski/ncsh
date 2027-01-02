# ncsh-bash: ncsh's line editor (ghost text autocompletions from ncsh history), ncsh history, and z for bash.
#
# Load it at the end of ~/.bashrc:
#     eval "$(ncsh-bash init bash)"
#
# Options, set before the eval line:
#     NCSH_BASH_NO_READLINE=1  only add z, keep bash's own line editor.
# At runtime:
#     NCSH_TAB=accept          a single tab accepts ghost text like the right arrow, two complete.
#     NCSH_Z_MAX=1000          the number of directories the z database keeps, 200 by default.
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
            NCSH_Z_MAX=${NCSH_Z_MAX-} command "$__ncsh_bash_bin" z "$@"
            return
            ;;
    esac
    local __ncsh_bash_dir
    __ncsh_bash_dir=$(NCSH_Z_MAX=${NCSH_Z_MAX-} command "$__ncsh_bash_bin" z "$@") || return
    [[ -n $__ncsh_bash_dir ]] && CDPATH= builtin cd -- "$__ncsh_bash_dir"
}

if [[ $- == *i* && -z ${NCSH_BASH_NO_READLINE-} && -z ${__ncsh_bash_loaded-} ]] &&
    (( BASH_VERSINFO[0] > 4 || (BASH_VERSINFO[0] == 4 && BASH_VERSINFO[1] >= 4) )); then

__ncsh_bash_loaded=1

# sets $? to $1, and $_ to the last argument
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

# Prints what bash's own prompt does about jobs: the number and process id of new background jobs, like [1] 1234, and
# the ones that ended, like [1]+  Done. Here bash keeps all of them, also programs that ran in the foreground.
# $1: status of the last command, or quiet to not print new jobs
__ncsh_bash_bg=$(set +u; printf '%s' "$!")
__ncsh_bash_known_jobs=' '
__ncsh_bash_resumed=' ' # process ids of jobs that bg started
__ncsh_bash_fg=' '      # before bash 5.1: process ids of jobs that fg continued
__ncsh_bash_report_jobs() {
    local -
    set +u # bash 4.4: ${!-} is an error without background jobs
    # no jobs before and no new ones, only programs that ran in the foreground.
    # 148: a job was stopped with Ctrl-Z, it isn't new when bg starts it
    if [[ $__ncsh_bash_known_jobs == ' ' && $! == "$__ncsh_bash_bg" && ${1-} != 148 ]]; then
        builtin jobs -n >/dev/null 2>&1
        return
    fi

    local list i number pid state known texts= IFS=$' \t\n'
    local -a rows=() text=()
    list=$(LC_ALL=C; builtin jobs -l)
    list=$(__ncsh_bash_list_jobs "$list" "${1-}") # its own process: BASH_REMATCH stays yours
    mapfile -t -s 1 rows <<<"$list"
    # all of them first: the + and - of jobs change when bash forgets one
    for i in "${!rows[@]}"; do
        read -r number pid state known <<<"${rows[i]}"
        case $state in
            Running) # one that was stopped is in the background now: bg, kill -CONT, or kill, that it's about to end from
                [[ $__ncsh_bash_known_jobs == *" $pid:stopped "* ]] && __ncsh_bash_resumed=" $pid $__ncsh_bash_resumed"
                ;;
            Stopped)
                text[i]=$(builtin jobs "%$number")
                # bash 5.3 printed the one that Ctrl-Z stopped
                (( BASH_VERSINFO[0] * 100 + BASH_VERSINFO[1] >= 503 )) &&
                    [[ ${1-} == 148 && ${text[i]} == "[$number]+"* ]] && text[i]=
                ;;
            *) [[ -n $known || $! != "$__ncsh_bash_bg" ]] && text[i]=$(builtin jobs "%$number") ;;
        esac
    done
    for i in "${!rows[@]}"; do
        read -r number pid state known <<<"${rows[i]}"
        case $state in
            Running) ;;
            Stopped) [[ $pid == "$!" ]] || known=known ;; # it ran in the foreground
            *)
                builtin jobs "%$number" >/dev/null 2>&1 # bash forgets it after this
                [[ -n ${text[i]-} ]] || continue
                if ! __ncsh_bash_is_background "$pid" "$known" "$state" "${text[i]}"; then
                    [[ -z $known && $pid == "$!" ]] || continue
                    text[i]= # fg on the same line
                fi
                ;;
        esac
        [[ -z $known && ${1-} != quiet ]] && printf '[%s] %s\n' "$number" "$pid" >&2
        [[ -n ${text[i]-} ]] && texts+=${text[i]}$'\n'
    done
    printf '%s' "$texts" >&2
    if [[ $! != "$__ncsh_bash_bg" && $__ncsh_bash_known_jobs == *" $! "* ]]; then
        __ncsh_bash_resumed=" $! $__ncsh_bash_resumed"
    fi
    __ncsh_bash_known_jobs=${list%%$'\n'*}
    __ncsh_bash_bg=$!
}

# if the job with the last process $1, that ended and that bash forgot, ran in the background: bash 5.1 and newer
# only keep the status of those. $2: set if it's a job from before the last command, $3: its state, $4: what bash prints about it
__ncsh_bash_is_background() {
    # stopped with Ctrl-Z, and then started by bg or killed. fg can have ended it when it wasn't
    [[ $__ncsh_bash_resumed == *" $1 "* ]] && return
    [[ $__ncsh_bash_fg == *" $1 "* ]] && return 1
    [[ $__ncsh_bash_known_jobs == *" $1:stopped "* && $3 != @(Done|Exit|Interrupt) ]] && return
    # wait can't tell: the last one is, and those that have an & after them in the command
    if (( BASH_VERSINFO[0] * 100 + BASH_VERSINFO[1] < 501 )) || [[ $4 == *'Exit 127 '* ]]; then
        [[ -n $2 || $1 == "$!" ]] && return
        local text=${4#*]?  }
        text=${text:24} # after the state
        text=${text//[[:space:]]/}
        [[ -n $text && "${__ncsh_bash_line//[[:space:]]/};" == *"$text&"[!\&]* ]]
        return
    fi
    builtin wait "$1" 2>/dev/null
    [[ $? != 127 ]]
}

# prints the process ids of all jobs that haven't ended on the first line (stopped ones also as 1234:stopped), then a
# line for each job: number, process id, state, and known if it's in __ncsh_bash_known_jobs. Without jobs that were
# stopped before, unless Ctrl-Z just stopped the current one again ($2 is 148).
# $1: output of jobs -l, a job is "[1]+ 1234 Running   COMMAND" and "     1235   | COMMAND" for the rest of a pipeline
# (with its own state after the process id when that's another one)
__ncsh_bash_list_jobs() {
    local line pids=' ' rows= known current= i
    local -a numbers=() last=() states=()
    while IFS= read -r line; do
        if [[ $line =~ ^\[([0-9]+)\][-+\ ]\ *([0-9]+)\ ([A-Za-z]+) ]]; then
            numbers+=("${BASH_REMATCH[1]}")
            last+=("${BASH_REMATCH[2]}")
            states+=("${BASH_REMATCH[3]}")
            [[ $line == "[${BASH_REMATCH[1]}]+"* ]] && current=$(( ${#last[@]} - 1 ))
        elif [[ ${#last[@]} -gt 0 && $line =~ ^\ +([0-9]+)\ +([A-Za-z]*).*\| ]]; then
            i=$(( ${#last[@]} - 1 ))
            last[i]=${BASH_REMATCH[1]}
            # it runs until all of its processes ended
            [[ -n ${BASH_REMATCH[2]} && ${states[i]} != Running ]] && states[i]=${BASH_REMATCH[2]}
        fi
    done <<<"$1"
    for i in "${!last[@]}"; do
        known=
        [[ $__ncsh_bash_known_jobs == *" ${last[i]} "* ]] && known=known
        [[ ${states[i]} == Running || ${states[i]} == Stopped ]] && pids+="${last[i]} "
        if [[ ${states[i]} == Stopped ]]; then
            pids+="${last[i]}:stopped "
            if [[ $__ncsh_bash_known_jobs == *" ${last[i]}:stopped "* ]]; then
                [[ $2 == 148 && $current == "$i" ]] || continue
            fi
        fi
        rows+=$'\n'"${numbers[i]} ${last[i]} ${states[i]} $known"
    done
    printf '%s%s' "$pids" "$rows"
}

# wait, with what bash's own prompt prints about the jobs: bash forgets them in wait, before the loop can look.
# While a command runs in the loop, everywhere else it's only bash's wait. Not in bash 4.4: signals don't end wait in a
# function there.
(( BASH_VERSINFO[0] >= 5 )) && wait() {
    if [[ -z ${__ncsh_bash_ran-} || $BASHPID != "$$" ]]; then
        builtin wait "$@"
        return
    fi
    local - __ncsh_bash_wait_for= status
    local -i version=BASH_VERSINFO[0]*100+BASH_VERSINFO[1]
    set +eu
    # all jobs, or one: bash prints the lines itself for wait -n, and since 5.3 for the others too
    if (( version < 503 )); then
        if (( $# == 0 )); then
            __ncsh_bash_wait_for=all
        elif [[ $# == 1 && $1 == [1-9%]* ]]; then
            __ncsh_bash_wait_for=$1
            # its process id: after wait -n the job is gone, and only the status is left
            [[ $1 == %* ]] && __ncsh_bash_wait_for=$(__ncsh_bash_job_pid "$1")
            [[ -n $__ncsh_bash_wait_for ]] && set -- "$__ncsh_bash_wait_for"
        fi
    fi
    if [[ -z $__ncsh_bash_wait_for ]]; then
        __ncsh_bash_report_new_jobs
        builtin wait "$@"
        status=$?
        (( version >= 503 )) && [[ ${1-} == -*n* ]] && __ncsh_bash_report_jobs # it doesn't in a function
        return "$status"
    fi

    __ncsh_bash_report_jobs
    local jobs=$(__ncsh_bash_running_jobs) pid before IFS=$' \t\n'
    while [[ ${jobs%%$'\n'*} == *[0-9]* ]]; do
        [[ $__ncsh_bash_wait_for == all || ${jobs%%$'\n'*} == *" $__ncsh_bash_wait_for "* ]] || break
        before=${jobs%%$'\n'*}
        builtin wait -n
        status=$?
        jobs=$(__ncsh_bash_running_jobs)
        if (( status > 128 )); then
            # bash forgets the job that wait -n returns. it knows all of them: a signal with a trap ended the wait
            for pid in $before; do
                [[ ${jobs#*$'\n'} == *" $pid "* ]] || continue 2
            done
            return "$status"
        fi
    done
    __ncsh_bash_report_jobs # one that ended between two lines here
    builtin wait "$@"
}

# the process id of job $1, that of the last process like $!
__ncsh_bash_job_pid() {
    local list
    list=$(LC_ALL=C; builtin jobs -l "$1" 2>/dev/null) || return
    __ncsh_bash_known_jobs=' '
    list=$(__ncsh_bash_list_jobs "$list" '')
    list=${list#*$'\n'} # number, process id, state
    list=${list#* }
    printf '%s' "${list%% *}"
}

# the process ids of the jobs that run, and on a second line of all that bash knows, with blanks around them
__ncsh_bash_running_jobs() {
    local __ncsh_bash_known_jobs=' ' list number pid state running=' ' all=' '
    list=$(LC_ALL=C; builtin jobs -l)
    list=$(__ncsh_bash_list_jobs "$list" '')
    while read -r number pid state; do
        [[ -n $pid ]] && all+="$pid "
        [[ $state == Running* ]] && running+="$pid "
    done <<<"${list#*$'\n'}"
    printf '%s\n%s' "$running" "$all"
}

# only the lines with the number and process id of new jobs, nothing about those that ended
__ncsh_bash_report_new_jobs() {
    [[ $! == "$__ncsh_bash_bg" ]] && return
    local list number pid state known IFS=$' \t\n'
    list=$(LC_ALL=C; builtin jobs -l)
    list=$(__ncsh_bash_list_jobs "$list" '')
    while read -r number pid state known; do
        [[ -n $number && -z $known && $state != Stopped ]] || continue
        # before 5.3 the ones that ended can have run in the foreground. They are reported after the command
        [[ $state == Running ]] || (( version >= 503 )) || continue
        printf '[%s] %s\n' "$number" "$pid" >&2
        __ncsh_bash_known_jobs+="$pid "
    done <<<"${list#*$'\n'}" # not < <( ): wait -n would wait for that
}

# $_ after Ctrl-C or Ctrl-Z ($1 is 130 or 148): it's the last argument of the loop's eval then, and the command didn't get
# to save it. Worked out from the text of the program they ended. Stays as it was for a pipeline, like in bash, and for
# what can't be expanded a second time, like $(...)
__ncsh_bash_interrupted_arg() {
    local - IFS=$' \t\n' line text=
    local -a args=()
    set +eu
    while IFS= read -r line; do
        case $1:$line in
            148:'['*']+ '*Stopped*) text=${line#*Stopped} ;;
            130:'['*']'*Interrupt*) text=${line#*Interrupt} ;; # the last one
        esac
    done < <(LC_ALL=C; builtin jobs)
    [[ -n ${text//[[:space:]]/} ]] || text=$__ncsh_bash_line # bash 5.3 forgot it
    [[ -z $text || $text == *[\;\|\&\(\)\<\>\`{}$'\n']* ]] && return
    eval "args=($text"$'\n)' 2>/dev/null
    (( ${#args[@]} )) && __ncsh_bash_arg=${args[${#args[@]}-1]}
}

# before bash 5.1 nothing else tells that a job ended in the foreground
__ncsh_bash_own_fg=
if (( BASH_VERSINFO[0] * 100 + BASH_VERSINFO[1] < 501 )); then
    __ncsh_bash_own_fg=1
    fg() {
        [[ -n ${__ncsh_bash_ran-} && $BASHPID == "$$" ]] && __ncsh_bash_fg+="$(__ncsh_bash_job_pid "${1:-%%}") "
        builtin fg "$@"
    }
fi

# load the completions of command $1, like bash does on the first tab. returns 1 if there was nothing to load.
__ncsh_bash_load_completion() {
    builtin complete -p -- "$1" >/dev/null 2>&1 && return 1
    local spec
    spec=$(builtin complete -p -D 2>/dev/null) || return 1
    [[ $spec == *' -F '* ]] || return 1
    spec=${spec##* -F }
    local -a COMP_WORDS=("$1" '') COMPREPLY=()
    local COMP_CWORD=1 COMP_LINE="$1 " COMP_POINT=$(( ${#1} + 1 )) COMP_TYPE=9 COMP_KEY=9
    "${spec%% *}" "$1" '' "$1" </dev/null >/dev/null 2>&1
    builtin complete -p -- "$1" >/dev/null 2>&1
}

# Answers the line editor's questions about completions, see nb_server_ask in ncsh_bash.c. It runs in a copy of this
# shell, so it knows its functions, variables and completions and can't change them.
__ncsh_bash_complete_server() {
    set +efuvx
    trap - DEBUG ERR RETURN
    IFS=$' \t\n'
    local kind out n cur
    local -a words replies
    exec {out}>&1 >/dev/null 2>&1

    # bash's own only works when bash itself calls the function
    compopt() {
        while (( $# )); do
            case $1 in
                -o) __ncsh_bash_opts+="$2 "; shift ;;
                +o) __ncsh_bash_opts=${__ncsh_bash_opts// $2 / }; shift ;;
                *) return 0 ;; # for another command
            esac
            shift
        done
    }

    while IFS= read -r -d '' kind; do
        replies=()
        __ncsh_bash_flags=+
        if [[ $kind == v ]]; then
            IFS= read -r -d '' cur
            mapfile -t replies < <(compgen -v -- "$cur")
        else
            IFS= read -r -d '' n
            words=()
            while (( n-- > 0 )); do
                IFS= read -r -d '' cur
                words+=("$cur")
            done
            IFS= read -r -d '' cur
            IFS= read -r -d '' COMP_LINE
            __ncsh_bash_complete "$cur"
        fi
        printf '%s\0' "$__ncsh_bash_flags" "${replies[@]}" '' >&"$out"
    done
}

# complete $1 as the last of words. sets replies, and flags: f filenames, n no space after it, d complete files
# instead, l the completions were loaded
__ncsh_bash_complete() {
    local cmd=${words[0]} spec func program try reply i
    local -a args actions
    COMP_WORDS=("${words[@]}")
    COMP_CWORD=$(( ${#words[@]} - 1 ))
    COMP_TYPE=9
    COMP_KEY=9

    if ! builtin complete -p -- "$cmd"; then
        # an alias for only another command: its completions
        if [[ -n ${BASH_ALIASES[$cmd]-} && ${BASH_ALIASES[$cmd]} != *[!A-Za-z0-9_./+-]* ]]; then
            cmd=${BASH_ALIASES[$cmd]}
            COMP_WORDS[0]=$cmd
            COMP_LINE=$cmd${COMP_LINE#"${words[0]}"}
        elif [[ $cmd == */* ]] && builtin complete -p -- "${cmd##*/}"; then
            cmd=${cmd##*/}
        fi
    fi
    COMP_POINT=${#COMP_LINE}

    # a function that returns 124 changed the completions of the command (loaded them): start again
    for try in 1 2 3; do
        __ncsh_bash_opts=' '
        func= program= actions=()
        if ! spec=$(builtin complete -p -- "$cmd"); then
            spec=$(builtin complete -p -D) || break
        fi
        eval "args=($spec)" # quoted by bash
        for (( i = 1; i < ${#args[@]}; ++i )); do
            case ${args[i]} in
                -o) __ncsh_bash_opts+="${args[++i]} " ;;
                -F) func=${args[++i]} ;;
                -C) program=${args[++i]} ;;
                -[AGWPSX]) actions+=("${args[i]}" "${args[++i]}") ;;
                -[abcdefgjksuv]) actions+=("${args[i]}") ;;
            esac
        done

        replies=()
        COMPREPLY=()
        [[ ${#actions[@]} -gt 0 ]] && mapfile -t replies < <(compgen "${actions[@]}" -- "$1")
        if [[ -n $func ]]; then
            "$func" "$cmd" "$1" "${COMP_WORDS[COMP_CWORD-1]}" </dev/null
            if [[ $? == 124 ]]; then
                [[ $spec == *' -D'* ]] && __ncsh_bash_flags+=l
                replies=()
                continue
            fi
        fi
        if [[ -n $program ]]; then
            mapfile -t -O "${#COMPREPLY[@]}" COMPREPLY < <(
                export COMP_LINE COMP_POINT COMP_TYPE COMP_KEY
                eval "$program"' "$cmd" "$1" "${COMP_WORDS[COMP_CWORD-1]}"' </dev/null)
        fi
        for reply in "${COMPREPLY[@]}"; do
            [[ -n $reply ]] && replies+=("$reply")
        done
        break
    done

    if [[ $__ncsh_bash_opts == *' plusdirs '* || ( ${#replies[@]} == 0 && $__ncsh_bash_opts == *' dirnames '* ) ]]; then
        mapfile -t -O "${#replies[@]}" replies < <(compgen -d -- "$1")
        __ncsh_bash_opts+='filenames '
    fi
    [[ $__ncsh_bash_opts == *' filenames '* ]] && __ncsh_bash_flags+=f
    [[ $__ncsh_bash_opts == *' nospace '* ]] && __ncsh_bash_flags+=n
    if [[ ${#replies[@]} == 0 && ( -z $spec || $__ncsh_bash_opts == *default\ * ) ]]; then
        __ncsh_bash_flags+=d
    fi
}

# read a command into __ncsh_bash_line. returns 1 to stop the loop.
__ncsh_bash_read() {
    __ncsh_bash_line=
    if [[ -n ${NCSH_BASH_DISABLE-} ]]; then
        __ncsh_bash_stop=1
        return 1
    fi

    # bash only reports job status changes at its own prompt, which doesn't run while the loop does
    # the loop did that with the status already, unless the command was interrupted
    __ncsh_bash_report_jobs "${__ncsh_bash_interrupted:+$__ncsh_bash_status}"
    __ncsh_bash_interrupted=

    # completions that a tab loaded in the copy of this shell, so that they aren't loaded again for each prompt
    if [[ -n ${__ncsh_bash_to_load-} ]]; then
        while [[ $__ncsh_bash_to_load == *$'\x1e'* ]]; do
            __ncsh_bash_load_completion "${__ncsh_bash_to_load##*$'\x1e'}"
            __ncsh_bash_to_load=${__ncsh_bash_to_load%$'\x1e'*}
        done
        __ncsh_bash_to_load=
        __ncsh_bash_report_jobs quiet
    fi

    local rc
    __ncsh_bash_ret "$__ncsh_bash_status" "$__ncsh_bash_arg" # $? and $_ in the prompt
    __ncsh_bash_ps1=${PS1@P}
    __ncsh_bash_line=$(
        # the server has to be a child of ncsh-bash, which ends it: exec makes this process ncsh-bash
        { coproc __ncsh_bash_srv { __ncsh_bash_complete_server; }; } 2>/dev/null
        export NCSH_BASH_CMDS=$(compgen -A function -A alias -A builtin -A keyword)
        export NCSH_BASH_PATH=$BASH NCSH_BASH_HISTEXPAND=${-//[^H]/} NCSH_BASH_WORDBREAKS=${COMP_WORDBREAKS-}
        export NCSH_TAB=${NCSH_TAB-}
        export NCSH_BASH_TYPED=${__ncsh_bash_typed-}
        # opened again: bash closes the descriptors of a coproc on exec
        if [[ -n ${__ncsh_bash_srv_PID-} && -e /dev/fd/${__ncsh_bash_srv[0]} ]]; then
            builtin exec "$__ncsh_bash_bin" readline --complete "$__ncsh_bash_srv_PID" --ps2 "${PS2@P}" \
                -- "$__ncsh_bash_ps1" 3<"/dev/fd/${__ncsh_bash_srv[0]}" 4>"/dev/fd/${__ncsh_bash_srv[1]}"
        fi
        builtin exec "$__ncsh_bash_bin" readline --ps2 "${PS2@P}" -- "$__ncsh_bash_ps1"
    )
    rc=$?
    __ncsh_bash_save=$'\n__ncsh_bash_last=$? __ncsh_bash_arg=$_'
    # after the line: keys typed after it while a completion was running, commands with completions to load,
    # and if it's unfinished, like a here-document without its end: a line after it would be a part of it
    __ncsh_bash_typed=
    if [[ $rc == 0 && $__ncsh_bash_line == *$'\n\x1f'* ]]; then
        __ncsh_bash_typed=${__ncsh_bash_line##*$'\n\x1f'}
        __ncsh_bash_line=${__ncsh_bash_line%$'\n\x1f'*}
    fi
    if [[ $rc == 0 && $__ncsh_bash_line == *$'\n\x1e'* ]]; then
        __ncsh_bash_to_load=$'\x1e'${__ncsh_bash_line##*$'\n\x1e'}
        __ncsh_bash_line=${__ncsh_bash_line%$'\n\x1e'*}
    fi
    if [[ $rc == 0 && $__ncsh_bash_line == *$'\n\x1d' ]]; then
        __ncsh_bash_save=
        __ncsh_bash_line=${__ncsh_bash_line%$'\n\x1d'}
    fi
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
#
# $_ is only right in the same eval as the command, so __ncsh_bash_save is evaluated with it and sets __ncsh_bash_last
# and __ncsh_bash_arg. It isn't reached when the command is interrupted or has a syntax error.
__ncsh_bash_loop='
__ncsh_bash_entry_status=$? __ncsh_bash_entry_arg=$_
[[ -n ${__ncsh_bash_ran-} ]] || __ncsh_bash_arg=$__ncsh_bash_entry_arg
__ncsh_bash_interrupted=${__ncsh_bash_ran:+${__ncsh_bash_last:-130}}
__ncsh_bash_status=${__ncsh_bash_interrupted:-$__ncsh_bash_entry_status}
__ncsh_bash_ran=
__ncsh_bash_stop=
if [[ -z ${NCSH_BASH_DISABLE-} && -t 0 && -t 1 ]]; then
    __ncsh_bash_enter
    [[ -n $__ncsh_bash_interrupted ]] && __ncsh_bash_interrupted_arg "$__ncsh_bash_interrupted"
    while
        __ncsh_bash_last=${__ncsh_bash_last:-$?}
        __ncsh_bash_ran_status=${__ncsh_bash_ran:+$__ncsh_bash_last}
        __ncsh_bash_status=${__ncsh_bash_ran_status:-$__ncsh_bash_status}
        __ncsh_bash_ran=
        if [[ -n $__ncsh_bash_ran_status ]]; then
            __ncsh_bash_report_jobs "$__ncsh_bash_ran_status"
            if [[ -n $__ncsh_bash_other_pc ]]; then
                __ncsh_bash_ret "$__ncsh_bash_status" "$__ncsh_bash_arg"
                eval -- "$__ncsh_bash_other_pc"
                __ncsh_bash_report_jobs quiet # programs they ran, like zoxide after cd
            fi
        fi
        __ncsh_bash_read
    do
        [[ -z $__ncsh_bash_line ]] && continue
        # %1 is fg %1
        [[ -n $__ncsh_bash_own_fg && $__ncsh_bash_line == %* && $__ncsh_bash_line != *"&" ]] &&
            __ncsh_bash_line="fg $__ncsh_bash_line"
        __ncsh_bash_report_jobs # background jobs that finished while the prompt was shown
        __ncsh_bash_ran=1
        __ncsh_bash_last=
        __ncsh_bash_ret "$__ncsh_bash_status" "$__ncsh_bash_arg"
        eval -- "$__ncsh_bash_line$__ncsh_bash_save"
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
