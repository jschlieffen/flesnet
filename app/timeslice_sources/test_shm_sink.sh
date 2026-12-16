#!/usr/bin/env bash
#
# Tests the shared memory sink (descriptors in shm) end to end:
#
#   1. create_archive: dtsatool -> .dtsa -> tsclient -D 1 -> .tsa
#   2. run_shm_test:   tsclient (.tsa -> shm)  +  timeslice_sources (shm, check
#                      against the .tsa files)
#
# Every program writes a log file (--log-file, --log-file-level STATUS) and
# its stdout/stderr. A test passes if all programs exit with 0, no log
# contains ERROR or FATAL, and the reader confirmed the expected number of
# descriptors in shm. A summary is printed at the end.
#
# Usage: edit the configuration and main() below, then run ./test_shm_sink.sh

set -u -o pipefail

# =============================================================================
# Configuration
# =============================================================================

# --- Executables (same names, different build folders) ----------------------
DTSATOOL="$HOME/flesnet_tsclient/flesnet/build/./dtsatool"
DTSCLIENT="$HOME/flesnet_tsclient/flesnet/build/./tsclient"      # tsclient with -D 1 (.dtsa input)
TSCLIENT="$HOME/flesnet_sink/flesnet/build/./tsclient"       # tsclient with the new shm sink
TIMESLICE_SOURCES="$HOME/flesnet_sink/flesnet/build/./timeslice_sources"

# --- Where archives and logs go ----------------------------------------------
ARCHIVE_DIR="/scratch/htc/jschlieffen/tsa_files_sink/"
LOG_DIR="./test_logs"

# --- Logging ------------------------------------------------------------------
LOG_LEVEL="STATUS"
# Set to 0 for programs that do not know --log-file (stdout/stderr are still
# captured in that case)
DTSATOOL_HAS_LOG_FILE=1
DTSCLIENT_HAS_LOG_FILE=1
TSCLIENT_HAS_LOG_FILE=1
TIMESLICE_SOURCES_HAS_LOG_FILE=1

# --- dtsatool -----------------------------------------------------------------
# The README uses both -o (parameter table) and -O (example); set what works.
DTSATOOL_OUTPUT_FLAG="-O"

# --- shm URIs -----------------------------------------------------------------
# Writer output: shm://<host>/<name>?<shm_args>   Reader input: shm://<host>/<name>
# Reference archives for the reader are passed as plain paths; set to "file:"
# if timeslice_sources expects URIs there.
REFERENCE_PREFIX=""

# --- Timing -------------------------------------------------------------------
# reader_first: the distributor drops items while no worker is registered, so
# the reader should be connected before the writer starts publishing.
START_ORDER="reader_first"   # reader_first | writer_first
START_DELAY=2                # seconds between the two starts
TEST_TIMEOUT=600             # seconds per program before it is killed
ARCHIVE_TIMEOUT=1800         # seconds per archive creation step

# =============================================================================
# Internals
# =============================================================================

RESULTS=()
BG_PIDS=()
# Colours, only when writing to a terminal (and NO_COLOR is not set)
if [[ -t 1 && -z ${NO_COLOR:-} ]]; then
  C_RESET=$'\e[0m'
  C_BOLD=$'\e[1m'
  C_DIM=$'\e[2m'
  C_RED=$'\e[31m'
  C_GREEN=$'\e[32m'
  C_YELLOW=$'\e[33m'
  C_BLUE=$'\e[34m'
  C_CYAN=$'\e[36m'
else
  C_RESET='' C_BOLD='' C_DIM='' C_RED='' C_GREEN='' C_YELLOW='' C_BLUE='' C_CYAN=''
fi

cleanup() {
  for pid in "${BG_PIDS[@]}"; do
    kill "$pid" 2>/dev/null
  done
}
trap cleanup EXIT
trap 'echo "interrupted"; exit 130' INT TERM

timestamp() { printf '%s[%s]%s' "$C_DIM" "$(date +%H:%M:%S)" "$C_RESET"; }
info()    { echo "$(timestamp) $*"; }
heading() { echo "$(timestamp) ${C_BOLD}${C_BLUE}$*${C_RESET}"; }
pass()    { echo "$(timestamp)   ${C_GREEN}${C_BOLD}PASS${C_RESET}${C_GREEN} $*${C_RESET}"; }
fail()    { echo "$(timestamp)   ${C_RED}${C_BOLD}FAIL${C_RESET}${C_RED} $*${C_RESET}" >&2; }
warn()    { echo "$(timestamp)   ${C_YELLOW}WARN${C_RESET} $*" >&2; }

# log_args <enabled> <logfile>: prints the logging options, one per line
log_args() {
  if [[ $1 == 1 ]]; then
    printf '%s\n' --log-file "$2" --log-file-level "$LOG_LEVEL"
  fi
}

# check_executable <path>
# check_executable <path>
check_executable() {
  local p=$1
  if [[ -x $p && -f $p ]]; then
    return 0
  fi
  fail "not executable: $(printf '%q' "$p")"
  if [[ $p == "~"* ]]; then
    echo "      '~' is not expanded inside quotes, use \$HOME instead" >&2
  elif [[ $p == *$'\r'* ]]; then
    echo "      path contains a carriage return (CRLF line endings in the script?)" >&2
  elif [[ ! -e $p ]]; then
    echo "      does not exist (relative to $(pwd))" >&2
  elif [[ -d $p ]]; then
    echo "      is a directory, not the program inside it" >&2
  else
    echo "      exists but is not executable:" >&2
    ls -l "$p" | sed 's/^/      /' >&2
  fi
  return 1
}

# check_logs <file>...: fails if any existing file contains ERROR or FATAL
check_logs() {
  local ok=0 f
  for f in "$@"; do
    [[ -f $f ]] || continue
    if grep -Eq '\b(ERROR|FATAL)\b' "$f"; then
      fail "errors in $f:"
      grep -E '\b(ERROR|FATAL)\b' "$f" | head -n 10 |
        sed "s/^/      ${C_DIM}/; s/\$/${C_RESET}/" >&2
      ok=1
    fi
  done
  return $ok
}

# check_exit <name> <code>: fails on a non-zero or timeout exit code
check_exit() {
  local name=$1 code=$2
  if [[ $code -eq 124 ]]; then
    fail "$name timed out"
    return 1
  elif [[ $code -ne 0 ]]; then
    fail "$name exited with code $code"
    return 1
  fi
}

record() { RESULTS+=("$1|$2"); }

# =============================================================================
# create_archive <name> <components> <ts_size> <num_ts> <min_ms> <max_ms> [extra dtsatool args...]
#
# Creates $ARCHIVE_DIR/<name>.dtsa and $ARCHIVE_DIR/<name>.tsa.
# Existing archives of the same name are recreated.
# =============================================================================
create_archive() {
  local name=$1 components=$2 ts_size=$3 num_ts=$4 min_ms=$5 max_ms=$6
  shift 6
  mkdir -p "$ARCHIVE_DIR" "$LOG_DIR/archives"
  local dir dtsa tsa log
  dir=$(cd "$ARCHIVE_DIR" && pwd)
  dtsa="$dir/$name.dtsa"
  tsa="$dir/$name.tsa"
  log="$(cd "$LOG_DIR/archives" && pwd)/$name"

  heading "create_archive $name: C=$components N=$ts_size n=$num_ts m=$min_ms M=$max_ms"
  check_executable "$DTSATOOL" && check_executable "$DTSCLIENT" || {
    record "archive $name" FAIL; return 1; }
  rm -f "$dtsa" "$tsa" "$log".*

  local -a dtsa_log tsa_log
  mapfile -t dtsa_log < <(log_args "$DTSATOOL_HAS_LOG_FILE" "$log.dtsatool.log")
  mapfile -t tsa_log < <(log_args "$DTSCLIENT_HAS_LOG_FILE" "$log.dtsclient.log")

  echo "$DTSATOOL" -d 1 "$DTSATOOL_OUTPUT_FLAG" "$dtsa" \
    -C "$components" -N "$ts_size" -n "$num_ts" -m "$min_ms" -M "$max_ms" \
    "$@" "${dtsa_log[@]}" >"$log.dtsatool.out" 2>&1
  timeout "$ARCHIVE_TIMEOUT" "$DTSATOOL" -d 1 "$DTSATOOL_OUTPUT_FLAG" "$dtsa" \
    -C "$components" -N "$ts_size" -n "$num_ts" -m "$min_ms" -M "$max_ms" \
    "$@" "${dtsa_log[@]}" >"$log.dtsatool.out" 2>&1
  local code=$?
  if ! check_exit dtsatool $code || ! check_logs "$log.dtsatool.log" ||
     [[ ! -s $dtsa ]]; then
    [[ -s $dtsa ]] || fail "no .dtsa file created: $dtsa"
    fail "see $log.dtsatool.out"
    record "archive $name" FAIL
    return 1
  fi

  timeout "$ARCHIVE_TIMEOUT" "$DTSCLIENT" -i "file:$dtsa" -o "file:$tsa" -D 1 \
    "${tsa_log[@]}" >"$log.dtsclient.out" 2>&1
  code=$?
  if ! check_exit "tsclient -D 1" $code || ! check_logs "$log.dtsclient.log" ||
     [[ ! -s $tsa ]]; then
    [[ -s $tsa ]] || fail "no .tsa file created: $tsa"
    fail "see $log.dtsclient.out"
    record "archive $name" FAIL
    return 1
  fi

  pass "created $tsa ($(du -h "$tsa" | cut -f1))"
  record "archive $name" PASS
  return 0
}

# =============================================================================
# run_shm_test <test_name> <shm_args> <expected_ts> <tsa_file>...
#
#   shm_args     query part of the writer URI, e.g. "size=4GiB" ("" for none)
#   expected_ts  number of timeslices the reader must confirm in shm
#                (0 = do not check the count)
#   tsa_file     archive(s) the writer publishes and the reader compares to
# =============================================================================
run_shm_test() {
  local test_name=$1 shm_args=$2 expected=$3
  shift 3
  local -a tsa_files=("$@")
  local shm_name="fles_in"
  mkdir -p "$LOG_DIR/$test_name"
  local log
  log="$(cd "$LOG_DIR/$test_name" && pwd)"
  rm -f "$log"/*

  local writer_uri="shm:$shm_name${shm_args:+?$shm_args}"
  local reader_uri="shm:$shm_name?window=2"

   heading "run_shm_test $test_name: ${C_CYAN}$writer_uri${C_RESET}${C_BOLD}${C_BLUE}, ${#tsa_files[@]} archive(s)"
  check_executable "$TSCLIENT" && check_executable "$TIMESLICE_SOURCES" || {
    record "test $test_name" FAIL; return 1; }
  local f
  for f in "${tsa_files[@]}"; do
    if [[ ! -s $f ]]; then
      fail "archive missing: $f"
      record "test $test_name" FAIL
      return 1
    fi
  done

  # Writer: one -i per archive
  local -a writer_args=()
  for f in "${tsa_files[@]}"; do
    writer_args+=(-i "file:$(cd "$(dirname "$f")" && pwd)/$(basename "$f")")
  done
  writer_args+=(-o "$writer_uri")
  local -a writer_log
  mapfile -t writer_log < <(log_args "$TSCLIENT_HAS_LOG_FILE" "$log/writer.log")
  writer_args+=("${writer_log[@]}")

  # Reader: shm input, reference archives, check mode
  local -a reader_args=(-i "$reader_uri")
  
  for f in "${tsa_files[@]}"; do
    reader_args+=(-I "$REFERENCE_PREFIX$(cd "$(dirname "$f")" && pwd)/$(basename "$f")")
  done
  reader_args+=(-c 1)
  local -a reader_log
  mapfile -t reader_log < <(log_args "$TIMESLICE_SOURCES_HAS_LOG_FILE" "$log/reader.log")
  reader_args+=("${reader_log[@]}")

  printf '%q ' "$TSCLIENT" "${writer_args[@]}" >"$log/writer.cmd"
  printf '%q ' "$TIMESLICE_SOURCES" "${reader_args[@]}" >"$log/reader.cmd"

  local writer_pid reader_pid
  start_writer() {
    timeout "$TEST_TIMEOUT" "$TSCLIENT" "${writer_args[@]}" \
      >"$log/writer.out" 2>&1 &
    writer_pid=$!
    BG_PIDS+=("$writer_pid")
  }
  start_reader() {

    timeout "$TEST_TIMEOUT" "$TIMESLICE_SOURCES" "${reader_args[@]}" \
      >"$log/reader.out" 2>&1 &
    reader_pid=$!
    BG_PIDS+=("$reader_pid")
  }

  if [[ $START_ORDER == reader_first ]]; then
    start_reader; sleep "$START_DELAY"; start_writer
  else
    start_writer; sleep "$START_DELAY"; start_reader
  fi

  wait "$reader_pid"; local reader_code=$?
  wait "$writer_pid"; local writer_code=$?

  # Evaluate
  local ok=0
  check_exit reader $reader_code || ok=1
  check_exit writer $writer_code || ok=1
  check_logs "$log/writer.log" "$log/reader.log" "$log/writer.out" \
    "$log/reader.out" || ok=1

  local found
  found=$(grep -c "descriptor found in shm" "$log/reader.out" 2>/dev/null)
  found=${found:-0}
  if [[ $expected -gt 0 && $found -ne $expected ]]; then
    fail "reader confirmed $found descriptors in shm, expected $expected"
    ok=1
  fi
  local summary
  summary=$(grep -E "descriptor check: [0-9]+ errors" "$log/reader.out" | tail -n 1)
  if [[ -n $summary && ! $summary =~ ": 0 errors" ]]; then
    fail "reader: $summary"
    ok=1
  fi

  # The writer removes the segment on exit; remove leftovers after a failure
  if [[ -e /dev/shm/$shm_name ]]; then
    [[ $ok -eq 0 ]] && warn "shm segment /dev/shm/$shm_name was not removed, removing it"
    rm -f "/dev/shm/$shm_name"
    ok=1
  fi

  if [[ $ok -eq 0 ]]; then
    pass "$test_name ($found descriptors confirmed)"
    record "test $test_name" PASS
  else
    fail "logs and commands in $log"
    record "test $test_name" FAIL
  fi
  return $ok
}

# print_summary: prints all results, returns 1 if anything failed
# print_summary: prints all results, returns 1 if anything failed
print_summary() {
  local failed=0 passed=0 total=0 entry status name
  echo
  echo "${C_BOLD}================ Summary ================${C_RESET}"
  for entry in "${RESULTS[@]}"; do
    status=${entry##*|}
    name=${entry%|*}
    total=$((total + 1))
    if [[ $status == PASS ]]; then
      passed=$((passed + 1))
      printf '  %s%-4s%s  %s\n' "${C_GREEN}${C_BOLD}" "$status" "$C_RESET" "$name"
    else
      failed=1
      printf '  %s%-4s%s  %s\n' "${C_RED}${C_BOLD}" "$status" "$C_RESET" "$name"
    fi
  done
  echo "${C_BOLD}=========================================${C_RESET}"
  if [[ $failed -eq 0 ]]; then
    echo "${C_GREEN}${C_BOLD}All $total passed${C_RESET}"
  else
    echo "${C_RED}${C_BOLD}$((total - passed)) of $total failed${C_RESET}"
  fi
  return $failed
}
# =============================================================================
# Test configurations: edit here
# =============================================================================
main() {
  local A=$ARCHIVE_DIR

  # create_archive <name> <C> <N> <n> <min_ms> <max_ms>
  create_archive small     1 100  200   1000    1000
  create_archive multicomp 4 100  200   1000  100000
  create_archive large     2 100   50 1000000 1000000

  # run_shm_test <name> <shm_args> <expected_ts> <tsa files...>
  run_shm_test small_default   ""            200 "$A/small.tsa"
  run_shm_test small_64MiB     "size=64MiB"  200 "$A/small.tsa"
  run_shm_test multicomp_1GiB  "size=1GiB"   200 "$A/multicomp.tsa"
  run_shm_test large_4GiB      "size=4GiB"    50 "$A/large.tsa"
  #run_shm_test two_archives    "size=2GiB"   400 "$A/small.tsa" "$A/multicomp.tsa"

  print_summary
}

main "$@"
