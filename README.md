# ncsh

An interactive unix shell focused on speed and building everything from scratch.

The goal is to build a shell with modern features and experience and as close to POSIX compliance as possible.

## Features

* Autocompletions as you type: autocompletions based on history and weight.
* Tab completes commands, paths and variables, with a list to choose from.
* History: command history tracked and can be cycled through using up/down keys.
* Manipulate input: home, end, CTRL+W to delete word, CTRL+U to delete line, etc.
* z: a native autojump/z-oxide/z command builtin.
* Working towards POSIX compliance.

### Controls

A lot of controls will feel familar to GNU readline applications like Bash.

* Right/left arrow keys move the cursor
* Up/down arrow keys move through your history
* home/end go to start and end of the line
* Ctrl+W deletes a word, Ctrl+U deletes the entire line
* If an autocompletion is visible and you are at the end of the line, right arrow or end (Ctrl+F, Ctrl+E) accepts it, and Ctrl+right (Alt+F) accepts its next word.
* Backspace and delete work as expected.
* Tab completes the command, path or variable at the cursor. When there are several, a list opens below the line: tab, shift+tab and the arrow keys choose, enter keeps the choice (press it again to run the line), escape closes the list. Typing goes on from the choice.
* With `NCSH_TAB=accept` in ncshrc, a single tab does what the right arrow does (accepts the autocompletion or moves the cursor), and two in quick succession do what tab does otherwise.

### History

History uses the same format as bash, text separated by newlines:

``` txt
ls -a --color
nvim .
gcc main.c -o prog
```

A command typed over several lines (an `if`, a loop, a function) is saved as one line, like bash: `for i in 1 2; do echo $i; done`.

You can add entries to history or remove entries from history. Typing 'history' displays the history.

If spaces included, surround with any type of quotes.

``` sh
# add entry to history.
history add "ls -a --color"

# remove entry from history. Removes duplicates from history then removes the entry specified.
history rm vim
history remove 'vim .'
```

You can also clean the history (remove all duplicates), or get the current history count.

``` sh
# get number of history entries
history count

# remove all duplicates from history
history clean
```

Commands are added to the history file as they're run, so sessions that are open at the same time (ncsh and ncsh-bash) don't overwrite each other's. A session sees the commands of others when it starts, or after `history clean` or `history rm`. When the file gets larger than 512 KB the last 1024 commands are kept. Commands that can't be saved as one line, like those with a here-document, aren't in the file.

### z? What is z?

The z command is a better cd command.

It uses your history and fuzzy matching to determine which directories you want to navigate to.

z maintains a 'z database' in a binary file in your ncsh config location. It maintains a score and last accessed time for all your files.

z tries to find the directory you entered after the z command using fuzzy finding with an fzf native implementation.

z combines the fzf score with a z score (how often and how recently you accessed that directory) to determine which directory to send you to.

If it takes you to the wrong directory, you can run the command again to go to your second highest scored directory matching that input.

z also searches for local directory matches, so you can use it like cd as well.

#### Examples

You want to go to a directory you have been to using z:

``` sh
# Instead of typing:
cd ~/repos/personal-repos/ncsh

# you can just type
z ncsh
```

When starting it is useful to add things to your z database:

``` sh
z add ~/repos/personal-repos/ncsh
z add /usr/bin
z add ~/.config

# You can now visit those directories like this:
z ncsh
z usr
z conf
```

You can remove entries from your z database if they are annoying you:

``` sh
z remove ~/ncsh
z rm /usr/bin
z rm ~/.config
```

To see what is in your z database, use the 'z print' command:

``` sh
z print
```

The absolute path of a directory always goes to that directory: `z /usr/bin` never goes to another match, like `/usr/local/bin`.

#### Size of the database

The z database keeps 200 directories. When it's full, a new one replaces the one with the lowest z score. To keep more (up to 10000), set `NCSH_Z_MAX` in ncshrc, or in `~/.bashrc` for ncsh-bash:

``` sh
NCSH_Z_MAX=1000
```

Use the same number in both, they share the database. A lower number doesn't remove directories that are already in the database, it only stops it from growing.

Shells that are open at the same time don't overwrite each other's changes. ncsh saves its changes to the database when it exits, and sees the changes of other shells when it starts.

#### z fzf?

z utilizes a native implementation of fzf based on [telescope-fzf-native.nvim](https://github.com/nvim-telescope/telescope-fzf-native.nvim).

This means, in addition to z being able to help you navigate better, you can also utilize [fzf syntax](https://github.com/junegunn/fzf#search-syntax):

| Token     | Match type                 | Description                          |
| --------- | -------------------------- | ------------------------------------ |
| `sbtrkt`  | fuzzy-match                | Items that match `sbtrkt`            |
| `'wild`   | exact-match (quoted)       | Items that include `wild`            |
| `^music`  | prefix-exact-match         | Items that start with `music`        |
| `.mp3$`   | suffix-exact-match         | Items that end with `.mp3`           |
| `!fire`   | inverse-exact-match        | Items that do not include `fire`     |
| `!^music` | inverse-prefix-exact-match | Items that do not start with `music` |
| `!.mp3$`  | inverse-suffix-exact-match | Items that do not end with `.mp3`    |

## Dependencies

Using 256 color terminal is recommended.

For code compilation and installation you don't need to install anything, ncsh only uses the C standard library and POSIX extensions.

Developed on Debian, so hopefully there are not issues with GLIBC, but please submit any linking issues found.

## Building from source

For more details on compilation, see COMPILE.md

``` sh
git submodule add https://github.com/a-eski/ttyio.git src/ttyio
make

# you can also build with clang. Requires clang 19+.
git submodule add https://github.com/a-eski/ttyio.git src/ttyio
make CC=clang

# on ubuntu/debian, you may have to install and use clang-19 explicitly.
git submodule add https://github.com/a-eski/ttyio.git src/ttyio
make CC=clang-19
```

## Running scripts and commands (noninteractive mode)

``` sh
ncsh -c 'echo hello; ls | wc -l'   # run commands
ncsh script.sh                     # run a script file
ncsh < script.sh                   # run a script from stdin
./script.sh                        # scripts starting with #!/usr/local/bin/ncsh (or wherever ncsh is installed)
ncsh -l                            # login shell: reads /etc/profile and ~/.profile, then ncshrc
ncsh -ic 'my_alias'                # run commands with ncshrc loaded
```

Options can be combined (`ncsh -euo pipefail -c ...`): `-c`, `-i`, `-l`/`--login`, `-s`, `--norc`, `--noprofile`, and the
letters of `set`. See `ncsh --help`.

* The exit status is the status of the last command, or the value passed to `exit`.
* A syntax error stops the script with status 2. Commands that can't be found exit with 127.
* Noninteractive mode doesn't load the rc file (unless `-i`), history, or the z database, and has no job control, like other shells running a script.
* `ncsh script.sh a b` and `ncsh -c 'echo $1' name a` set `$0`, `$1` ... `$#`, `$@`; `set --` and `shift` change them.
* Words are expanded like bash: quotes, `$VAR`, `${VAR:-default}` and the other `${}` forms, `$(command)`,
  `$((1 + 2))`, field splitting and globbing. Differences that are left are tracked in [BASH_PARITY.md](BASH_PARITY.md).

* `if`, `while`, `until`, `for`, `case`, functions, `{ }`, `( )`, here-documents, `[[ ]]`, and redirections on any
  command work like bash.

* `set -e`, `-u`, `-x`, `-o pipefail` and the other common options work like bash. Scripts read from stdin are read
  as they run, so `read` in the script reads the lines after it.

* Indexed arrays work like bash: `a=(x y)`, `${a[@]}`, `${#a[@]}`, `a+=(z)`, `read -a`, `$PIPESTATUS`,
  `BASH_REMATCH`.

* Job control like bash: Ctrl-Z, `jobs`, `fg`, `bg`, `kill %1`, `wait %1`. `trap` for signals, `EXIT` and `ERR`.

* Associative arrays (`declare -A`), `mapfile`/`readarray`, and process substitution (`<(cmd)`, `>(cmd)`) work like
  bash.

* `read` has bash's `-a -d -n -N -p -r -s -t -u`, and `declare` has `-a -A -f -F -g -i -l -n -p -r -u -x`.

* For use as a login shell: `select`, `time`, `shopt` (extglob, globstar, nullglob, dotglob, autocd and others), `umask`,
  `ulimit`, `getopts`, `let`, `hash`, `pushd`/`popd`/`dirs`, `fc`, `times`, `suspend`, `logout`, `wait -n`, `|&`, `{fd}>`,
  `export -f`, `${x@Q}` and the other `@` forms work like bash.

* `PS1` and `PS2` set the prompt, with bash's escapes: `PS1='\u@\h:\w\$ '` in ncshrc. Without `PS1` it's ncsh's own.

Known limitations: see [BASH_PARITY.md](BASH_PARITY.md), and the bugs in
[development/KNOWN_ISSUES.md](development/KNOWN_ISSUES.md).

Math moved to bash syntax: `$((1 + 1))`. `$(...)` is command substitution, like other shells.
Redirections belong to the command they're written on, like bash: `sort | wc -c < file` redirects `wc`.

## Installation

``` sh
# install after building
sudo make install

# set as your shell
# note: not fully posix compliant so you will likely have issues
#   for example, gdb does not work with ncsh as main shell
#   you can set as your startup program instead
sudo usermod -s /bin/ncsh <username>
```

### Installation Notes

* sudo make install ONLY calls the install command to add the ELF executable to /usr/local.
* Install directory is by default /usr/local.
* Pass in DESTDIR if you want to install it somewhere else.
* History file ncsh_history, ncshrc, and z database files are stored at $XDG_CONFIG_HOME/ncsh if XDG_CONFIG_HOME is set, or else at $HOME/.config/ncsh.
* ncshrc is a shell script the interactive shell runs at startup, like .bashrc:

``` sh
alias ll='ls -l'
export EDITOR=nvim
PATH="$PATH:$HOME/bin"
mkcd() { mkdir -p "$1" && cd "$1"; }
```

  Lines in the older format, `PATH+=dir` and `ALIAS name=value`, still work.

## Using ncsh from bash (ncsh-bash)

ncsh-bash brings ncsh's line editor (ghost text autocompletions from your history), ncsh history, and z to bash, so you can keep bash as your shell.

[ncsh-bash.md](ncsh-bash.md) is the setup guide. In short:

``` sh
make ncsh_bash
sudo make install_bash

# add to the end of ~/.bashrc
eval "$(ncsh-bash init bash)"
```

What you get:
* Ghost text autocompletions while typing, from ncsh history. Right arrow or end accepts the suggestion, Ctrl+right only its next word.
* Tab completion: commands (PATH, functions, aliases, builtins), variables, paths, and bash's own completions for each command, like git branches and options. Ctrl-C ends one that takes too long. Several are shown in a list below the line, like in ncsh.
* Up/down arrow and Ctrl-R search over ncsh history. History is shared with ncsh.
* z, using the same z database as ncsh.
* Pasted text is inserted as it is, and runs when you press Enter.
* Ctrl-Left and Ctrl-Right move by word, Alt-. inserts the last argument of the previous command (again for older ones).
* Commands are added to bash's history file as they're run, so they're kept when the terminal is closed.

Options:
* `NCSH_BASH_NO_READLINE=1` (set before the eval line): only add z, keep bash's own line editor.
* `NCSH_TAB=accept` (at any time, usually in `~/.bashrc`): a single tab does what the right arrow does, two in quick succession complete.
* `NCSH_Z_MAX=1000` (at any time): the number of directories the z database keeps, see [z](#size-of-the-database).
* `NCSH_BASH_DISABLE=1` (at any time): switch to bash's own line editor, `unset NCSH_BASH_DISABLE` to switch back.

How it works: bash's line editor can't draw ghost text, so a read/eval loop runs from `PROMPT_COMMAND`.
Each command is read by `ncsh-bash readline` and then run by bash itself at the top level, so cd, variables, functions, aliases, jobs, and your prompt (PS1, PS2, PS0, other PROMPT_COMMANDs) behave like normal bash.
Unfinished commands (open quotes, `if` without `fi`, heredocs) are detected with `bash -n` and continue on the next line with PS2.

Limitations:
* Requires bash 4.4+.
* Multiline commands are kept in bash history but not in ncsh history (it stores one command per line).
* Tools that hook bash's DEBUG trap to detect when a command starts (bash-preexec, atuin) also see the loop's own commands.
* A job that `wait` ended on the same line that started it, like `sleep 1 & wait`, has no `Done` line before bash 5.3.
* `$_` keeps its earlier value when Ctrl-C or Ctrl-Z ends a command.

## Running tests

Please see COMPILE.md.

## Goals

### Short-term

* Closer to bash, tracked in [BASH_PARITY.md](BASH_PARITY.md): multiple commands in if and for bodies, functions, case
* Alias expansion (aliases with spaces not expanded correctly)
* ~~Have .ncshrc utilize builtins instead of DSL~~ (done: ncshrc is a script)
* Finish set/unset, enable/disable, export implementations

### Long-term

* More rc file configurations
* More compile-time configurations
* Frecency-based autocomplete
* Custom prompt colors, backgrounds
* Improve noninteractive mode
* Add command-line flags for noninteractive mode
* Better POSIX compliance
