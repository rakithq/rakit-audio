"""Checks the structs of a C API that can grow, in two ABI files from abidw.

A struct that starts with a uint32_t struct_size member can get new members
at its end (docs/c-api-rules.md, rule 4). abidiff reports that as an ABI
change, so scripts/abi-check.sh gives it a suppression for these structs.
That suppression also hides a change to an old member of the same struct, so
this script checks the old members itself.

    python3 scripts/abi-structs.py suppressions OLD.abi
        Prints an abidiff suppression for the structs of OLD.abi that can
        grow, or nothing when there are none.

    python3 scripts/abi-structs.py check OLD.abi NEW.abi
        Checks that each struct of OLD.abi that can grow is in NEW.abi and
        starts with the same members: the same names, offsets and types.

Exit status: 0 on success, 1 when the check finds a change, 2 on a usage
error or an ABI file that the script cannot read.
"""

import sys
import xml.etree.ElementTree as ElementTree


class Abi:
    """The types of one ABI file, by id."""

    def __init__(self, path):
        try:
            root = ElementTree.parse(path).getroot()
        except ElementTree.ParseError as error:
            raise ElementTree.ParseError("%s: %s" % (path, error)) from error
        self.types = {}
        self.structs = {}
        for element in root.iter():
            type_id = element.get("id")
            if type_id is not None:
                self.types[type_id] = element
            # A struct can be in more than one translation unit, and a
            # declaration with no members can come first.
            if (
                element.tag == "class-decl"
                and element.get("is-declaration-only") != "yes"
                and element.get("name") is not None
            ):
                self.structs.setdefault(element.get("name"), element)

    def members(self, struct, open_structs=frozenset()):
        """The members of a struct as (name, offset, type) tuples."""
        result = []
        for member in struct.findall("data-member"):
            variable = member.find("var-decl")
            result.append(
                (
                    variable.get("name"),
                    member.get("layout-offset-in-bits"),
                    self.describe(variable.get("type-id"), open_structs),
                )
            )
        return result

    def describe(self, type_id, open_structs, through_pointer=False):
        """A text that names a type and all that its layout depends on.

        Behind a pointer (through_pointer), a struct or a union is given by
        its name only.
        """
        element = self.types.get(type_id)
        if element is None:
            return "?"
        tag = element.tag
        if tag == "type-decl":
            return element.get("name")
        if tag == "typedef-decl":
            return (
                element.get("name")
                + "="
                + self.describe(element.get("type-id"), open_structs, through_pointer)
            )
        if tag == "qualified-type-def":
            qualifiers = [q for q in ("const", "volatile", "restrict") if element.get(q) == "yes"]
            return " ".join(
                qualifiers + [self.describe(element.get("type-id"), open_structs, through_pointer)]
            )
        if tag == "pointer-type-def":
            # A pointer does not depend on the layout of its target, but a
            # change of the target type is still a change of the member.
            # abidw gives "const name*" as a pointer to a qualified type, to a
            # typedef, to the struct.
            return self.describe(element.get("type-id"), open_structs, True) + "*"
        if tag == "array-type-def":
            lengths = [s.get("length", "?") for s in element.findall("subrange")]
            return self.describe(element.get("type-id"), open_structs) + "".join(
                "[" + length + "]" for length in lengths
            )
        if tag == "enum-decl":
            return "enum " + element.get("name", "?")
        if tag == "function-type":
            parameters = [
                self.describe(p.get("type-id"), open_structs) for p in element.findall("parameter")
            ]
            result = element.find("return")
            returned = self.describe(result.get("type-id"), open_structs) if result is not None else "?"
            return returned + "(" + ",".join(parameters) + ")"
        if tag in ("class-decl", "union-decl"):
            kind = "struct " if tag == "class-decl" else "union "
            name = element.get("name", "?")
            if through_pointer or name in open_structs:
                return kind + name
            inner = open_structs | {name}
            members = [
                "%s@%s:%s" % (member, offset, member_type)
                for member, offset, member_type in self.members(element, inner)
            ]
            return kind + name + "{" + ";".join(members) + "}"
        return tag

    def growable_structs(self):
        """The names of the structs that start with struct_size."""
        names = []
        for name, struct in sorted(self.structs.items()):
            members = struct.findall("data-member")
            if members:
                first = members[0]
                variable = first.find("var-decl")
                if (
                    variable is not None
                    and variable.get("name") == "struct_size"
                    and first.get("layout-offset-in-bits") == "0"
                ):
                    names.append(name)
        return names


def print_suppressions(old):
    names = old.growable_structs()
    if not names:
        return 0
    print("[suppress_type]")
    print("  type_kind = struct")
    print("  name_regexp = ^(" + "|".join(names) + ")$")
    print("  has_data_member_inserted_at = end")
    print("  has_size_change = yes")
    # A struct that a function takes or gives by value cannot grow.
    print("  accessed_through = reference-or-pointer")
    return 0


def check(old, new):
    failures = 0
    for name in old.growable_structs():
        new_struct = new.structs.get(name)
        if new_struct is None:
            print("abi-structs: struct %s was removed" % name, file=sys.stderr)
            failures += 1
            continue
        old_members = old.members(old.structs[name])
        new_members = new.members(new_struct)
        if new_members[: len(old_members)] != old_members:
            print(
                "abi-structs: struct %s changed a member that it had before:" % name,
                file=sys.stderr,
            )
            for index, member in enumerate(old_members):
                after = new_members[index] if index < len(new_members) else None
                if after != member:
                    print("  before: %s at bit %s, %s" % member, file=sys.stderr)
                    print(
                        "  after:  %s" % ("%s at bit %s, %s" % after if after else "(none)"),
                        file=sys.stderr,
                    )
            failures += 1
    return 1 if failures else 0


def main(arguments):
    try:
        if len(arguments) == 2 and arguments[0] == "suppressions":
            return print_suppressions(Abi(arguments[1]))
        if len(arguments) == 3 and arguments[0] == "check":
            return check(Abi(arguments[1]), Abi(arguments[2]))
    except (OSError, ElementTree.ParseError) as error:
        # Exit status 1 means an ABI change, so a file that the script cannot
        # read is a usage error.
        print("abi-structs: %s" % error, file=sys.stderr)
        return 2
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
