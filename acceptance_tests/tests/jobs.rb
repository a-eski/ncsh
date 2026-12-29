# frozen_string_literal: true

# job control (Ctrl-Z, jobs, bg, fg, kill %N) and aliases, which only the interactive shell has

require './acceptance_tests/tests/common'

CTRL_Z = 26.chr
CTRL_D = 4.chr

def stopped_job_test(row)
  assert_check_new_row(row)
  @tty.send_line('sleep 30')
  sleep 0.5
  @tty.send_keys(CTRL_Z)
  sleep 0.5
  row += 1
  row += 1 if @tty.row(row).to_s.strip.empty? || @tty.row(row).to_s.include?('^Z')
  @tty.assert_row_like(row, 'Stopped')
  @tty.assert_row_like(row, 'sleep 30')
  row += 1
  assert_check_new_row(row)
  @tty.send_line('jobs')
  row += 1
  @tty.assert_row(row, '[1]+  Stopped                 sleep 30')
  row += 1
  test_passed('Ctrl-Z stops the job test')
  row
end

def bg_kill_test(row)
  assert_check_new_row(row)
  @tty.send_line('bg')
  row += 1
  @tty.assert_row(row, '[1]+ sleep 30 &')
  row += 1
  assert_check_new_row(row)
  @tty.send_line('jobs')
  row += 1
  @tty.assert_row(row, '[1]+  Running                 sleep 30 &')
  row += 1
  assert_check_new_row(row)
  @tty.send_line_then_sleep('kill %1', SLEEP_TIME)
  row += 1
  assert_check_new_row(row)
  @tty.send_line('jobs')
  row += 1
  @tty.assert_row(row, '[1]+  Terminated              sleep 30')
  row += 1
  test_passed('bg and kill %1 test')
  row
end

def fg_test(row)
  assert_check_new_row(row)
  @tty.send_line('cat')
  sleep 0.5
  @tty.send_keys(CTRL_Z)
  sleep 0.5
  row += 1
  row += 1 if @tty.row(row).to_s.strip.empty? || @tty.row(row).to_s.include?('^Z')
  @tty.assert_row_like(row, 'Stopped')
  row += 1
  assert_check_new_row(row)
  @tty.send_line('fg')
  row += 1
  @tty.assert_row(row, 'cat')
  row += 1
  @tty.send_line('back in cat')
  row += 1
  @tty.assert_row(row, 'back in cat')
  @tty.send_keys(CTRL_D)
  sleep 0.5
  row += 1
  assert_check_new_row(row)
  test_passed('fg test')
  row
end

def background_done_test(row)
  assert_check_new_row(row)
  @tty.send_line('sleep 0.2 &')
  row += 1
  @tty.assert_row_like(row, '[1] ')
  row += 1
  sleep 0.6
  assert_check_new_row(row)
  @tty.send_line('echo after')
  row += 1
  @tty.assert_row(row, '[1]+  Done                    sleep 0.2')
  row += 1
  @tty.assert_row(row, 'after')
  row += 1
  test_passed('background job Done notice test')
  row
end

def alias_pipe_test(row)
  assert_check_new_row(row)
  @tty.send_line(%(alias up='echo abc | tr a-z A-Z'))
  row += 1
  assert_check_new_row(row)
  @tty.send_line('up')
  row += 1
  @tty.assert_row(row, 'ABC')
  row += 1
  assert_check_new_row(row)
  @tty.send_line('alias up')
  row += 1
  @tty.assert_row(row, %(alias up='echo abc | tr a-z A-Z'))
  row += 1
  test_passed('alias with a pipe test')
  row
end

def jobs_tests(row)
  starting_tests('job control')
  row = stopped_job_test(row)
  row = bg_kill_test(row)
  row = fg_test(row)
  row = background_done_test(row)
  starting_tests('aliases')
  alias_pipe_test(row)
end
