#!/usr/bin/env ruby
# frozen_string_literal: true

# End to end tests for ncsh-bash: bash running the integration script from `ncsh-bash init bash` in a terminal.
# Run with: make acceptance_tests_bash
# Uses a temporary HOME (and unsets XDG_CONFIG_HOME), so the real history file and z database are never touched.

require 'ttytest'
require 'tmpdir'
require 'fileutils'

NCSH_BASH = File.expand_path('../bin/ncsh-bash', __dir__)
PROMPT = '$ '
CONTINUATION_PROMPT = '> '
CTRLZ = 26.chr

def test_passed(test)
  puts "#{test} passed"
end

def setup_home
  home = Dir.mktmpdir('ncsh_bash_acceptance_')
  FileUtils.mkdir_p(File.join(home, '.config', 'ncsh'))
  File.write(File.join(home, '.config', 'ncsh', 'ncsh_history'),
             "echo hello world\ngit status\necho hello world\nls -la\n")
  FileUtils.mkdir_p(File.join(home, 'projects', 'deep_project'))
  FileUtils.touch(File.join(home, 'unique_file.txt'))
  File.write(File.join(home, 'rc.bash'), <<~RC)
    PS1='#{PROMPT}'
    PS2='#{CONTINUATION_PROMPT}'
    HISTFILE=#{home}/.bash_history
    prompt_hook() { LAST_STATUS=$?; [[ -n $RUN_IN_HOOK ]] && /bin/true; return $LAST_STATUS; }
    PROMPT_COMMAND=prompt_hook
    eval "$(#{NCSH_BASH} init bash)"
  RC
  home
end

def new_terminal(home)
  # debug builds: leak reports would print on every exit of ncsh-bash readline, other sanitizer errors still abort
  cmd = "cd #{home} && env -u XDG_CONFIG_HOME HOME=#{home} ASAN_OPTIONS=detect_leaks=0:abort_on_error=1 " \
        "bash --noprofile --rcfile #{home}/rc.bash -i; echo \"bash exited $?\""
  TTYtest.new_terminal(cmd, width: 120, height: 40, max_wait_time: 4, use_return_for_newline: true)
end

# clear the screen (Ctrl-L in ncsh's line editor) so each test starts at the top
def reset
  @tty.send_keys(TTYtest::CTRLL)
  @tty.assert_row(0, PROMPT.strip)
  @tty.assert_cursor_position(PROMPT.length, 0)
end

# whole line as one tmux argument: tmux treats a lone ; argument (send_keys_one_at_a_time) as a command separator
def run(line)
  @tty.send_keys(line)
  @tty.send_return
end

def startup_test
  # the system bashrc may print messages first (like ubuntu's sudo hint), wait for the prompt then start clean
  @tty.assert_contents_match_regexp(/^\$\s*$/.source)
  reset
  test_passed('startup')
end

def ghost_text_test
  reset
  @tty.send_keys_one_at_a_time('ec')
  # ghost text from ncsh history after the cursor
  @tty.assert_row(0, "#{PROMPT}echo hello world")
  @tty.assert_cursor_position(PROMPT.length + 2, 0)
  @tty.send_right_arrow # accept
  @tty.assert_cursor_position(PROMPT.length + 'echo hello world'.length, 0)
  @tty.send_return
  @tty.assert_row(1, 'hello world')
  @tty.assert_row(2, PROMPT.strip)
  test_passed('ghost text')
end

def history_added_during_session_test
  reset
  run('echo ncsh-bash-unique-1234')
  @tty.assert_row(1, 'ncsh-bash-unique-1234')
  reset
  @tty.send_keys_one_at_a_time('echo ncsh-bash-u')
  @tty.assert_row(0, "#{PROMPT}echo ncsh-bash-unique-1234")
  @tty.send_keys(TTYtest::CTRLU)
  test_passed('history added during session')
end

def shell_state_test
  reset
  run('x=42; declare -a arr=(1 2 3); cd projects')
  @tty.assert_row(1, PROMPT.strip) # wait for the next prompt before typing
  run('echo "$x ${#arr[@]} ${PWD##*/}"')
  @tty.assert_row(2, '42 3 projects')
  run('cd ~')
  test_passed('shell state persists (variables, declare, cd)')
end

def exit_status_test
  reset
  run('false')
  @tty.assert_row(1, PROMPT.strip)
  run('echo "status=$? prompt_command_saw=$LAST_STATUS"')
  @tty.assert_row(2, 'status=1 prompt_command_saw=1')
  test_passed('exit status and PROMPT_COMMAND')
end

# a program run by another PROMPT_COMMAND (zoxide's hook after cd) isn't reported as a finished job
def prompt_command_program_test
  reset
  run('RUN_IN_HOOK=1')
  @tty.assert_row(1, PROMPT.strip)
  run('echo hooked')
  @tty.assert_row(2, 'hooked')
  @tty.assert_row(3, PROMPT.strip)
  run('RUN_IN_HOOK=')
  @tty.assert_row(4, PROMPT.strip)
  test_passed('program in PROMPT_COMMAND')
end

def ctrl_c_test
  reset
  run('sleep 10')
  sleep 0.3
  @tty.send_keys(TTYtest::CTRLC)
  @tty.assert_row(2, PROMPT.strip)
  run('echo status=$?')
  @tty.assert_row(3, 'status=130')

  # Ctrl-C at the prompt discards the line (bestline clears it, like in ncsh) and sets $? to 130
  reset
  @tty.send_keys_one_at_a_time('echo discarded')
  @tty.send_keys(TTYtest::CTRLC)
  @tty.send_keys_one_at_a_time('ec')
  @tty.assert_contents_include("#{PROMPT}echo hello world") # new prompt with ghost text, ncsh's editor again
  @tty.send_keys(TTYtest::CTRLU)
  run('echo status=$?')
  @tty.assert_contents_include('status=130')
  raise 'line discarded with Ctrl-C was run' if @tty.rows.include?('discarded')

  test_passed('Ctrl-C')
end

def ctrl_z_test
  reset
  run('sleep 10')
  sleep 0.3
  @tty.send_keys(CTRLZ)
  @tty.assert_contents_include('Stopped')
  reset
  run('echo resumed; kill %1')
  @tty.assert_row(1, 'resumed')
  sleep 0.3
  run('true') # job status changes are reported before the next prompt or the next command, depending on timing
  @tty.assert_contents_include('Terminated')
  test_passed('Ctrl-Z, loop resumes')
end

def multiline_test
  reset
  run('for i in 1 2; do')
  @tty.assert_row(1, CONTINUATION_PROMPT.strip)
  run('echo item$i; done')
  @tty.assert_row(2, 'item1')
  @tty.assert_row(3, 'item2')

  reset
  run('cat <<EOF')
  @tty.assert_row(1, CONTINUATION_PROMPT.strip)
  run('heredoc line')
  @tty.assert_row(2, CONTINUATION_PROMPT.strip)
  run('EOF')
  @tty.assert_row(3, 'heredoc line')

  reset
  run("echo 'open")
  @tty.assert_row(1, CONTINUATION_PROMPT.strip)
  run("quote'")
  @tty.assert_row(2, 'open')
  @tty.assert_row(3, 'quote')
  test_passed('multiline input')
end

def tab_completion_test
  reset
  @tty.send_keys_one_at_a_time('ls uniq')
  @tty.send_keys(TTYtest::TAB)
  @tty.assert_row(0, "#{PROMPT}ls unique_file.txt")
  @tty.send_return
  @tty.assert_row(1, 'unique_file.txt')

  reset
  @tty.send_keys_one_at_a_time('ls proj')
  @tty.send_keys(TTYtest::TAB)
  @tty.assert_row(0, "#{PROMPT}ls projects/")
  @tty.send_keys(TTYtest::CTRLU)
  test_passed('tab completion')
end

def completion_list_test
  run('mkdir list; cd list; touch f_{100..163}_with_a_long_name.txt f_dir; rm f_dir; mkdir f_dir')
  reset
  @tty.send_keys_one_at_a_time('ls f')
  @tty.send_keys(TTYtest::TAB)
  @tty.assert_row(0, "#{PROMPT}ls f_")
  @tty.assert_row_starts_with(1, 'f_100_with_a_long_name.txt  f_101_with_a_long_name.txt  f_102')
  @tty.assert_row_starts_with(8, 'f_128_with_a_long_name.txt')
  @tty.assert_row(9, 'rows 1-8 of 17')
  @tty.assert_row(10, '')
  @tty.assert_cursor_position(PROMPT.length + 5, 0)

  @tty.send_down_arrows(10) # scrolls
  @tty.assert_row(0, "#{PROMPT}ls f_136_with_a_long_name.txt")
  @tty.assert_row_starts_with(1, 'f_108_with_a_long_name.txt')
  @tty.assert_row_starts_with(8, 'f_136_with_a_long_name.txt')
  @tty.assert_row(9, 'rows 3-10 of 17')
  @tty.send_up_arrows(10) # to the last row
  @tty.assert_row(8, 'f_dir/')
  @tty.assert_row(9, 'rows 10-17 of 17')

  @tty.send_keys(TTYtest::ESCAPE)
  @tty.assert_row(0, "#{PROMPT}ls f_")
  @tty.assert_row(1, '')
  @tty.assert_row(9, '')
  @tty.assert_cursor_position(PROMPT.length + 5, 0)
  @tty.send_keys(TTYtest::CTRLU)

  # at the bottom of the screen it scrolls up to make room
  run('clear; seq 60')
  @tty.assert_row(39, PROMPT.strip)
  @tty.send_keys_one_at_a_time('ls f_')
  @tty.send_keys(TTYtest::TAB)
  @tty.assert_row(29, '60')
  @tty.assert_row(30, "#{PROMPT}ls f_")
  @tty.assert_row(39, 'rows 1-8 of 17')
  @tty.assert_cursor_position(PROMPT.length + 5, 30)
  @tty.send_keys(TTYtest::TAB)
  @tty.assert_row(30, "#{PROMPT}ls f_100_with_a_long_name.txt")
  @tty.send_return # keeps the choice
  @tty.assert_row(31, '')
  @tty.assert_row(30, "#{PROMPT}ls f_100_with_a_long_name.txt")
  @tty.send_return
  @tty.assert_row(31, 'f_100_with_a_long_name.txt')

  # a line that's longer than the screen is wide, and one that ends at its edge
  [[114, 'f_', 2], [112, '', 0]].each do |count, second_row, cursor|
    reset
    @tty.send_keys("ls #{'x' * count} f_")
    @tty.send_keys(TTYtest::TAB)
    @tty.assert_row(1, second_row)
    @tty.assert_row_starts_with(2, 'f_100_with_a_long_name.txt')
    @tty.assert_cursor_position(cursor, 1)
    @tty.send_down_arrows(10)
    @tty.assert_row_starts_with(2, 'f_108_with_a_long_name.txt')
    @tty.assert_row(10, 'rows 3-10 of 17')
    @tty.send_keys(TTYtest::ESCAPE)
    @tty.assert_row(2, '')
    @tty.assert_cursor_position(cursor, 1)
    @tty.assert_row_starts_with(0, "#{PROMPT}ls xxx")
    @tty.send_keys(TTYtest::CTRLU)
  end
  run('cd ..; rm -r list')
  test_passed('completion list')
end

def z_test
  reset
  run('z projects && z deep_project && pwd')
  @tty.assert_row_ends_with(1, '/projects/deep_project') # no messages about creating the z database
  @tty.assert_row(2, PROMPT.strip)
  run('cd / && z deep && pwd') # from anywhere, by part of the name
  @tty.assert_row_ends_with(3, '/projects/deep_project')
  @tty.assert_row(4, PROMPT.strip)
  run('z zzz_does_not_exist; echo status=$?')
  @tty.assert_row_like(5, 'No such file or directory') # error from z on stderr
  @tty.assert_row(6, 'status=1')
  @tty.assert_row(7, PROMPT.strip)
  run('cd ~')
  test_passed('z')
end

def history_expansion_test
  reset
  run('echo bang')
  @tty.assert_row(2, PROMPT.strip)
  run('!!')
  @tty.assert_row(3, 'echo bang') # expanded line is printed, like bash does
  @tty.assert_row(4, 'bang')
  test_passed('history expansion')
end

def disable_test
  reset
  run('NCSH_BASH_DISABLE=1')
  @tty.assert_row(1, PROMPT.strip)
  @tty.send_keys_one_at_a_time('ec')
  # bash's own line editor: no ghost text
  @tty.assert_row(1, "#{PROMPT}ec")
  @tty.send_keys(TTYtest::CTRLU)
  run('unset NCSH_BASH_DISABLE')
  @tty.assert_row(2, PROMPT.strip)
  @tty.send_keys(TTYtest::CTRLL)
  @tty.send_keys_one_at_a_time('ec')
  @tty.assert_row(0, "#{PROMPT}echo hello world")
  @tty.send_keys(TTYtest::CTRLU)
  test_passed('NCSH_BASH_DISABLE')
end

def ctrl_d_exits_test
  reset
  @tty.send_keys(TTYtest::CTRLD)
  @tty.assert_contents_include('bash exited 0')
  test_passed('Ctrl-D exits')
end

def history_file_test(home)
  history = File.read(File.join(home, '.config', 'ncsh', 'ncsh_history')).lines.map(&:chomp)
  raise 'ncsh history missing commands' unless history.include?('echo ncsh-bash-unique-1234') &&
                                               history.include?('echo bang')
  raise 'multiline command saved in ncsh history' if history.any? { |line| line.start_with?('for i in 1 2; do') }
  raise 'unexpanded history expansion saved' if history.include?('!!')

  test_passed('ncsh history file')
end

abort "#{NCSH_BASH} not found, run make ncsh_bash first" unless File.executable?(NCSH_BASH)

home = setup_home
begin
  puts '===== Starting ncsh-bash acceptance tests ====='
  @tty = new_terminal(home)
  startup_test
  ghost_text_test
  history_added_during_session_test
  shell_state_test
  exit_status_test
  prompt_command_program_test
  ctrl_c_test
  ctrl_z_test
  multiline_test
  tab_completion_test
  completion_list_test
  z_test
  history_expansion_test
  disable_test
  ctrl_d_exits_test
  history_file_test(home)
  puts 'ALL NCSH-BASH ACCEPTANCE TESTS PASSED'
rescue TTYtest::MatchError
  @tty&.print
  raise
ensure
  FileUtils.remove_entry(home)
end
