#!/bin/sh
# Tests scripts/compare-benchmarks.py with fake benchmark programs that print
# fixed results, so that the test needs no real build and no quiet machine.
#
#   sh tests/scripts/check_compare_benchmarks.sh SOURCE_DIR
#
# Exit status: 0 if all cases pass, 1 if not.
set -u

if [ $# -ne 1 ]; then
    echo "usage: $0 SOURCE_DIR" >&2
    exit 2
fi
script="$(cd "$1" && pwd)/scripts/compare-benchmarks.py"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT INT TERM
failures=0

# Writes a fake program $work/NAME that prints one benchmark line for each
# "name:median:allocations" argument, and adds its name to $work/order.
fake() {
    name=$1
    shift
    {
        echo '#!/bin/sh'
        echo "echo $name >>'$work/order'"
        for entry in "$@"; do
            benchmark=${entry%%:*}
            rest=${entry#*:}
            median=${rest%%:*}
            allocations=${rest#*:}
            printf "echo '{\"benchmark\":\"%s\",\"median_ms\":%s,\"allocations\":%s}'\n" \
                "$benchmark" "$median" "$allocations"
        done
    } >"$work/$name"
    chmod +x "$work/$name"
}

# Runs the script on two fakes and checks its exit status and that its
# output has a text. The benchmark update_unchanged must not allocate, as in
# a library with a "frame with no change" target.
check() {
    description=$1
    expected_status=$2
    expected_text=$3
    shift 3
    output=$(python3 "$script" --rounds 2 --no-allocation update_unchanged "$@" 2>&1)
    status=$?
    if [ "$status" -ne "$expected_status" ] || ! printf '%s' "$output" | grep -qF -- "$expected_text"; then
        echo "FAIL: $description (status $status)"
        printf '%s\n' "$output"
        failures=$((failures + 1))
    else
        echo "ok: $description"
    fi
}

fake base "update_changed:1.00:0" "update_unchanged:0.002:0"
fake same "update_changed:1.05:0" "update_unchanged:0.002:0"
fake slower "update_changed:1.20:0" "update_unchanged:0.002:0"
fake tiny "update_changed:1.00:0" "update_unchanged:0.004:0"
fake allocating "update_changed:1.00:0" "update_unchanged:0.002:3"
fake added "update_changed:1.00:0" "update_unchanged:0.002:0" "parse:4.0:0"

# Writes a fake program $work/NAME that prints a fixed text and exits with a
# status.
fake_text() {
    printf '#!/bin/sh\ncat <<"END"\n%s\nEND\nexit %s\n' "$2" "$3" >"$work/$1"
    chmod +x "$work/$1"
}

fake renamed "update_changed_new:1.00:0" "update_unchanged:0.002:0"
fake no_unchanged "update_changed:1.00:0"
fake_text silent "no results" 0
fake_text garbage "{not json" 0
fake_text no_median '{"benchmark":"update_changed"}' 0
fake_text no_allocations '{"benchmark":"update_changed","median_ms":1.0}' 0
fake_text crashing '{"benchmark":"update_changed","median_ms":1.0,"allocations":0}' 139

check "a change within the limit passes" 0 "| ok |" "$work/base" "$work/same"
check "a benchmark more than 10% slower fails" 1 "slower than 1.10x" "$work/base" "$work/slower"
check "a short benchmark slower by less than the floor passes" 0 "+100.0%" "$work/base" "$work/tiny"
check "an allocation in a frame with no change fails" 1 "must be 0" "$work/base" "$work/allocating"
check "a benchmark that only the new build has is reported" 0 "| new |" "$work/base" "$work/added"
check "the table goes to the summary file" 0 "| ok |" "$work/base" "$work/same" --summary "$work/summary.md"
check "a benchmark that the new build lost fails" 1 "| missing |" "$work/base" "$work/renamed"
check "a new build with no update_unchanged fails" 1 "| missing |" "$work/base" "$work/no_unchanged"
check "a program that prints no results is a tool error" 2 "no benchmark results" "$work/base" "$work/silent"
check "a line that is not JSON is a tool error" 2 "not JSON" "$work/base" "$work/garbage"
check "a line with no median is a tool error" 2 "median_ms" "$work/base" "$work/no_median"
check "a program that fails is a tool error" 2 "failed (139)" "$work/base" "$work/crashing"
check "a program that is not there is a tool error" 2 "cannot run" "$work/base" "$work/nothing"
check "no rounds is a usage error" 2 "rounds" --rounds 0 "$work/base" "$work/same"
check "a summary file that cannot be written is a tool error" 2 "cannot write" "$work/base" "$work/same" --summary "$work/no/such/folder/summary.md"
check "with no base, the results of the new build are reported" 0 "| 1.0000 |" --no-base "$work/base"
check "with no base, an allocation in a frame with no change fails" 1 "must be 0" --no-base "$work/allocating"
check "with no base, a program that fails is a tool error" 2 "failed (139)" --no-base "$work/crashing"
check "with no base, a new build with no update_unchanged fails" 1 "| missing |" --no-base "$work/no_unchanged"
check "a line with no allocations is a tool error" 2 "allocations" "$work/base" "$work/no_allocations"
check "a second benchmark with no allocation must be there" 1 "| \`parse\` | | | | missing |" --no-allocation parse "$work/base" "$work/same"
check "a second benchmark with no allocation passes" 0 "| ok |" --no-allocation parse "$work/added" "$work/added"
rows=$(python3 "$script" --rounds 1 --no-allocation update_unchanged --no-allocation update_unchanged \
    "$work/base" "$work/allocating" 2>/dev/null | grep -c "must be 0")
if [ "$rows" -ne 1 ]; then
    echo "FAIL: a --no-allocation name given twice gives $rows rows"
    failures=$((failures + 1))
else
    echo "ok: a --no-allocation name given twice gives one row"
fi

# Without --no-allocation, allocations do not count.
output=$(python3 "$script" --rounds 1 "$work/base" "$work/allocating" 2>&1)
status=$?
if [ "$status" -ne 0 ] || printf '%s' "$output" | grep -qF "must be 0"; then
    echo "FAIL: without --no-allocation, an allocation fails (status $status)"
    printf '%s\n' "$output"
    failures=$((failures + 1))
else
    echo "ok: without --no-allocation, an allocation passes"
fi
output=$(python3 "$script" --rounds 1 --no-base "$work/no_unchanged" 2>&1)
status=$?
if [ "$status" -ne 0 ]; then
    echo "FAIL: without --no-allocation, no benchmark is required (status $status)"
    printf '%s\n' "$output"
    failures=$((failures + 1))
else
    echo "ok: without --no-allocation, no benchmark is required"
fi

# Each row of a table has as many cells as its header, so that the result
# text shows in a rendered table.
for case in "--no-base $work/allocating" "--no-base $work/no_unchanged" \
    "$work/base $work/allocating" "$work/base $work/renamed"; do
    # shellcheck disable=SC2086 # the case holds several arguments
    widths=$(python3 "$script" --rounds 1 --no-allocation update_unchanged $case 2>/dev/null |
        awk -F'|' '/^\|/ { print NF }' | sort -u | wc -l)
    if [ "$widths" -ne 1 ]; then
        echo "FAIL: the table of '$case' has rows of other widths"
        failures=$((failures + 1))
    else
        echo "ok: the table of '$case' has rows of one width"
    fi
done

# The program that runs first changes at each round.
rm -f "$work/order"
python3 "$script" --rounds 3 "$work/base" "$work/same" >/dev/null 2>&1
order=$(tr '\n' ' ' <"$work/order")
if [ "$order" != "base same same base base same " ]; then
    echo "FAIL: the order of the runs is '$order'"
    failures=$((failures + 1))
else
    echo "ok: the program that runs first changes at each round"
fi
if ! grep -qF "C API benchmarks" "$work/summary.md"; then
    echo "FAIL: the summary file has no table"
    failures=$((failures + 1))
fi

if [ "$failures" -ne 0 ]; then
    echo "$failures case(s) failed"
    exit 1
fi
echo "all cases passed"
