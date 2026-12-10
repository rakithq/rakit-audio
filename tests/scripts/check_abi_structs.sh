#!/bin/sh
# Tests scripts/abi-structs.py with small ABI files in the abidw format, so
# that the test needs no libabigail.
#
#   sh tests/scripts/check_abi_structs.sh SOURCE_DIR
#
# Exit status: 0 if all cases pass, 1 if not.
set -u

if [ $# -ne 1 ]; then
    echo "usage: $0 SOURCE_DIR" >&2
    exit 2
fi
script="$1/scripts/abi-structs.py"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT INT TERM
failures=0

# Writes an ABI file with the types that the cases share and the given
# struct declarations.
#   write_abi FILE STRUCTS...
write_abi() {
    file=$1
    shift
    {
        echo "<abi-corpus version='2.4'><abi-instr address-size='64'>"
        echo "<type-decl name='unsigned int' size-in-bits='32' id='u32'/>"
        echo "<type-decl name='int' size-in-bits='32' id='i32'/>"
        echo "<typedef-decl name='uint32_t' type-id='u32' id='t-u32'/>"
        echo "<typedef-decl name='int32_t' type-id='i32' id='t-i32'/>"
        echo "<type-decl name='void' id='void'/>"
        echo "<pointer-type-def type-id='void' size-in-bits='64' id='void-ptr'/>"
        for struct in "$@"; do
            echo "$struct"
        done
        echo "</abi-instr></abi-corpus>"
    } >"$file"
}

# A struct or a union with members given as "name:offset:type-id" words.
#   record TAG NAME MEMBERS...
record() {
    tag=$1
    name=$2
    shift 2
    printf "<%s name='%s' size-in-bits='256' id='s-%s'>" "$tag" "$name" "$name"
    for member in "$@"; do
        member_name=${member%%:*}
        rest=${member#*:}
        offset=${rest%%:*}
        type=${rest#*:}
        printf "<data-member layout-offset-in-bits='%s'><var-decl name='%s' type-id='%s'/></data-member>" \
            "$offset" "$member_name" "$type"
    done
    echo "</$tag>"
}

#   struct NAME MEMBERS...
struct() {
    record class-decl "$@"
}

#   union NAME MEMBERS...
union() {
    record union-decl "$@"
}

# Runs the script and checks its exit status and, optionally, that its output
# contains a text.
#   expect NAME STATUS TEXT ARGUMENTS...
expect() {
    name=$1
    expected=$2
    text=$3
    shift 3
    python3 "$script" "$@" >"$work/output" 2>&1
    status=$?
    if [ "$status" -ne "$expected" ]; then
        echo "FAILED: $name: exit status $status, expected $expected" >&2
        sed 's/^/    /' "$work/output" >&2
        failures=$((failures + 1))
    elif [ -n "$text" ] && ! grep -qF -- "$text" "$work/output"; then
        echo "FAILED: $name: the output has no '$text'" >&2
        sed 's/^/    /' "$work/output" >&2
        failures=$((failures + 1))
    fi
}

desc_v1=$(struct desc struct_size:0:t-u32 version:32:t-u32 data:64:void-ptr)
frozen=$(struct frozen first:0:void-ptr second:64:void-ptr)
write_abi "$work/old.abi" "$desc_v1" "$frozen"

write_abi "$work/same.abi" "$desc_v1" "$frozen"
expect "the same structs pass" 0 "" check "$work/old.abi" "$work/same.abi"

write_abi "$work/appended.abi" \
    "$(struct desc struct_size:0:t-u32 version:32:t-u32 data:64:void-ptr more:128:void-ptr)" \
    "$frozen"
expect "a member added at the end passes" 0 "" check "$work/old.abi" "$work/appended.abi"

write_abi "$work/retyped.abi" \
    "$(struct desc struct_size:0:t-u32 version:32:t-i32 data:64:void-ptr more:128:void-ptr)" \
    "$frozen"
expect "a member with a new type fails" 1 "desc" check "$work/old.abi" "$work/retyped.abi"

write_abi "$work/renamed.abi" \
    "$(struct desc struct_size:0:t-u32 revision:32:t-u32 data:64:void-ptr)" "$frozen"
expect "a renamed member fails" 1 "desc" check "$work/old.abi" "$work/renamed.abi"

write_abi "$work/moved.abi" \
    "$(struct desc struct_size:0:t-u32 version:64:t-u32 data:128:void-ptr)" "$frozen"
expect "a moved member fails" 1 "desc" check "$work/old.abi" "$work/moved.abi"

write_abi "$work/removed.abi" "$(struct desc struct_size:0:t-u32 version:32:t-u32)" "$frozen"
expect "a removed member fails" 1 "desc" check "$work/old.abi" "$work/removed.abi"

write_abi "$work/gone.abi" "$frozen"
expect "a removed struct fails" 1 "desc" check "$work/old.abi" "$work/gone.abi"

# abidw gives "const style*" for a typedef of a struct as a pointer to a
# qualified type, to a typedef, to the struct. The pointer does not depend on
# the layout of the struct, so a member added at the end of style passes.
pointer_types="<typedef-decl name='style' type-id='s-style' id='t-style'/>
<qualified-type-def type-id='t-style' const='yes' id='c-style'/>
<pointer-type-def type-id='c-style' size-in-bits='64' id='p-c-style'/>
<pointer-type-def type-id='t-style' size-in-bits='64' id='p-style'/>"
holder=$(struct holder struct_size:0:t-u32 style:64:p-c-style)
write_abi "$work/pointer-old.abi" "$pointer_types" "$holder" \
    "$(struct style struct_size:0:t-u32 color:32:t-u32)"
write_abi "$work/pointer-grown.abi" "$pointer_types" "$holder" \
    "$(struct style struct_size:0:t-u32 color:32:t-u32 extra:64:t-u32)"
expect "a member added at the end of a struct behind a const typedef pointer passes" 0 "" \
    check "$work/pointer-old.abi" "$work/pointer-grown.abi"
write_abi "$work/pointer-not-const.abi" "$pointer_types" \
    "$(struct holder struct_size:0:t-u32 style:64:p-style)" \
    "$(struct style struct_size:0:t-u32 color:32:t-u32)"
expect "a pointer that loses const fails" 1 "holder" \
    check "$work/pointer-old.abi" "$work/pointer-not-const.abi"

# A change in a union member is a change of the member that holds the union.
value=$(struct value struct_size:0:t-u32 data:32:s-data)
write_abi "$work/union-old.abi" "$value" "$(union data f:0:t-u32 g:0:void-ptr)"
write_abi "$work/union-retyped.abi" "$value" "$(union data f:0:t-i32 g:0:void-ptr)"
expect "a changed union member fails" 1 "value" \
    check "$work/union-old.abi" "$work/union-retyped.abi"

# A file that is not an ABI file is a failure of the script, not an ABI change.
echo "not xml" >"$work/broken.abi"
expect "a broken ABI file gives a usage error" 2 "broken.abi" \
    check "$work/old.abi" "$work/broken.abi"

expect "the suppressions name each struct that starts with struct_size" 0 \
    "name_regexp = ^(desc)\$" suppressions "$work/old.abi"
python3 "$script" suppressions "$work/old.abi" >"$work/suppressions" 2>&1
# Only a member added at the end, and only for a struct used through a pointer
# (docs/c-api-rules.md, rule 9.1).
for line in "has_data_member_inserted_at = end" "accessed_through = reference-or-pointer"; do
    if ! grep -qF -- "$line" "$work/suppressions"; then
        echo "FAILED: the suppressions have no '$line'" >&2
        failures=$((failures + 1))
    fi
done
if grep -q frozen "$work/suppressions"; then
    echo "FAILED: the suppressions name a struct with no struct_size" >&2
    failures=$((failures + 1))
fi

write_abi "$work/none.abi" "$frozen"
expect "with no struct that can grow, the suppressions are empty" 0 "" \
    suppressions "$work/none.abi"
if [ -s "$work/output" ]; then
    echo "FAILED: the suppressions are not empty" >&2
    failures=$((failures + 1))
fi

expect "the script needs a command" 2 ""

if [ "$failures" -ne 0 ]; then
    echo "$failures cases failed" >&2
    exit 1
fi
echo "all cases passed"
