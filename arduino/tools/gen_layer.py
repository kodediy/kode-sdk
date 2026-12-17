#!/usr/bin/env python3
"""kode.h into the Arduino library Kode: src/KodeArduino.h and keywords.txt.

    arduino/tools/gen_layer.py                  write both files
    arduino/tools/gen_layer.py --check          exit 1 when a file on disk is not what kode.h says
    arduino/tools/gen_layer.py --all-calls FILE write a sketch that names every method once

A function of kode.h becomes one method that calls it and does nothing else,
so a sketch reads as Arduino and runs the SDK itself:

    kode_led_set_color(c)         Kode.led.setColor(c)
    kode_widget_set_text(w, ...)  w.setText(...)         w is a KodeWidget
    kode_draw_pixel(c, ...)       c.drawPixel(...)       c is a KodeCanvas
    kode_exit()                   Kode.exit()

The rule is place(); the names it cannot give are in RENAMED. A function the
rule would name with a C++ keyword, two that would share a name, or one named
as a group stop the run, so kode.h cannot grow a call this file passes over;
a line of RENAMED that names no function of kode.h stops it too.

Some functions have no method, because a sketch has a better call for the
job: those of LEFT_OUT, every function of a group in LEFT_OUT_GROUPS, and an
event's name, kode_event_<name>(void), which a sketch names by its constant
KODE_EVENT_<NAME>. left_out() lists them, and a line of a table that names
nothing in kode.h, or an event's name with no constant, stops the run.
DEFAULTS gives trailing parameters that are NULL, or one plain value, in the
common case a default in the method's declaration (burst(caught) throws yellow
sparks); a line kode.h does not bear out stops the run.

A narrow integer passed by value (NARROW) is an int32_t in the method, which
hands kode.h the number brought into the narrow type's range, so 256 asks for
255 instead of 0. A handle's class is built from kode.h's handle by name and
tests true when kode.h made it; it is no number either way. A node taken
after the handle, as kode_node_set_parent()'s parent, is a KodeNode, which
every other node's class turns into, so sprite.setParent(group) builds; any
other handle there stops the run.

A method shares its name with another's only as an overload of OVERLOADED,
told apart by the type it takes (ball.bounceOff(bat), ball.bounceOff(bricks)),
or as the second method of BOTH_WAYS, which takes one value for two of the
call's parameters (moveWithPad(260)). A handle of PASSED_HANDLES may follow a
method's own, its class befriending the classes that take it; such a method is
defined after every class, which are all declared ahead of the first.

KodeTimer is the layer's own, from no call: passed() is true once when its
seconds have gone by, on kode_uptime_ms(); periods missed whole count as one.

A function that takes a format is three methods: the format with arguments,
where an argument that holds a text (a String) is passed as its characters;
a text alone, shown as it is, so "50%" shows 50%; and an object that holds a
text, shown as it is.

A method's comment is the Doxygen block of the call it wraps, so the IDE shows
kode.h's contract: its first line names the call, a call of kode.h named in it
is the layer's method where there is one, a parameter the method does not take
is left out (a handle's, which the object carries, is "this widget" in the
text), a narrow number says it is taken as int32_t, and a handle answered says
its class. The format's other two methods add their own words after its
brief. A block the rule cannot map (none, a tag it does not know, a parameter
named that is not taken, a handle's call named with arguments) stops the run.
Two things pass it unseen: a call named without its parentheses keeps its C
name, and a handle's parameter named in plain words, without @p, stays as
kode.h writes it.

The layer's names at file scope are the object Kode, its class Kode_Sdk, a
class Kode_<group> behind each Kode.<group>, the handles' classes and an alias
Kode<Type> for each kode_<type>_t. An alias is "Kode" and capitalised words
with no underscore, so no class of a group can be one; check_names() stops
the run on any two names that are one all the same.

The board's variant includes the header from its pins_arduino.h, so a sketch
names Kode with no include, as it names Serial. The variant also starts the
SDK before setup(), so kode_init.h is no part of the layer: a sketch has no
start to call.

Both files are checked in, so a sketch never needs Python; CI runs --check so
they cannot drift. The --all-calls sketch only has to build: its calls are
linked and never made.
"""
import argparse
import re
import sys
from collections import namedtuple
from pathlib import Path

SDK = Path(__file__).resolve().parent.parent.parent
LIBRARY = SDK / "arduino" / "libraries" / "Kode"
HEADER = Path("components") / "kode" / "include" / "kode.h"
COLORS_HEADER = Path("components") / "kode" / "internal" / "include" / "kode_colors.h"
INPUTS = (HEADER, COLORS_HEADER)
OUT_HEADER = Path("src") / "KodeArduino.h"
OUT_KEYWORDS = Path("keywords.txt")

# The handles: a function whose first parameter has one of these types is a
# method of the handle's class, and a function that answers one answers the class.
HANDLES = {
    "kode_node_t": "KodeNode",
    "kode_screen_t": "KodeScreen",
    "kode_widget_t": "KodeWidget",
    "kode_canvas_t": "KodeCanvas",
    "kode_sprite_t": "KodeSprite",
    "kode_shape_t": "KodeShape",
    "kode_label_t": "KodeLabel",
    "kode_group_t": "KodeGroup",
    "kode_crowd_t": "KodeCrowd",
}

# The handles a method may take after its own, as a crowd in ball.bounceOff(bricks): the class hands its
# value to the call and names as friends the classes whose methods take it. Any other handle there stops
# the run.
PASSED_HANDLES = ("kode_crowd_t",)

# What a handle's class says it is, for its @brief.
HANDLE_BRIEFS = {
    "kode_node_t": "Any node of a kept screen",
    "kode_screen_t": "A kept screen",
    "kode_widget_t": "A widget of the screen",
    "kode_canvas_t": "A canvas of the screen or of its stage",
    "kode_sprite_t": "A sprite of the screen's stage",
    "kode_shape_t": "A rectangle, a circle or a line of the screen's stage",
    "kode_label_t": "A label of the screen's stage",
    "kode_group_t": "A group of the screen's stage",
    "kode_crowd_t": "A crowd of the screen's stage: hidden copies of one picture",
}

# A node is a screen, a widget, a canvas or a stage node, and the calls that take a kode_node_t are methods
# of each class that stands for one, as the class's own: widget.move(), sprite.setTurn(). KodeNode is any of
# them, for a node an event names. The table gives, per class, the node calls it takes by their method's
# name, or None for all of them: a call kode.h refuses for a kind answers its refusal, so a new node call
# reaches every class. A screen takes none of the placing calls, and its remove() is kode_screen_remove()'s.
NODE_HANDLE = "kode_node_t"
NODE_CALLS = {
    "kode_node_t":   None,
    "kode_widget_t": None,
    "kode_canvas_t": None,
    "kode_screen_t": ("connect", "disconnect"),
    "kode_sprite_t": None,
    "kode_shape_t":  None,
    "kode_label_t":  None,
    "kode_group_t":  None,
    "kode_crowd_t":  None,
}

# The node calls a class leaves to a method of its own by the same name, as class -> names: a widget's
# setColor() is kode_widget_set_color(), which paints it where kode_node_set_color() refuses it. A name
# here that is no node call, that NODE_CALLS does not give the class, or that the class has no method of
# its own for, stops the run, as does a line for kode_node_t, whose methods are the node calls.
NODE_OWN = {
    "kode_widget_t": ("setColor",),
}

# The signals, by the constant of kode.h that names the event: one on<Signal>() method, which is
# kode_node_connect() for that constant, on each class of the third column. kode_node_connect() has no
# method of its own; a constant of kode.h's signals that has no line here, or a line whose constant kode.h
# lacks, stops the run.
SIGNAL_CALL = "kode_node_connect"
SIGNAL_CONSTANT = re.compile(r"^#[ \t]*define[ \t]+(KODE_EVENT_(?:NODE|SCREEN)_[A-Z0-9_]+)[ \t]+\"", re.M)
SIGNALS = (
    ("onPressed",  "KODE_EVENT_NODE_PRESSED",  ("kode_node_t", "kode_widget_t", "kode_canvas_t")),
    ("onChanged",  "KODE_EVENT_NODE_CHANGED",  ("kode_node_t", "kode_widget_t", "kode_canvas_t")),
    ("onSelected", "KODE_EVENT_NODE_SELECTED", ("kode_node_t", "kode_widget_t", "kode_canvas_t")),
    ("onShown",    "KODE_EVENT_SCREEN_SHOWN",  ("kode_node_t", "kode_screen_t")),
    ("onHidden",   "KODE_EVENT_SCREEN_HIDDEN", ("kode_node_t", "kode_screen_t")),
    ("onTouched",  "KODE_EVENT_NODE_TOUCHED",  ("kode_node_t", "kode_canvas_t", "kode_sprite_t", "kode_shape_t",
                                                "kode_label_t", "kode_group_t")),
)

# The names the rule cannot give, as (group, method); "" is Kode itself.
# `new` and `delete` are C++ keywords, so a screen is shown and a file removed;
# kode_rest() shares its group's name; kode_print() takes a format, which
# Arduino calls printf. kode_pin_power_*() feed the expansion header and are
# all the layer keeps of kode_pin_*(), so their group is the header.
RENAMED = {
    "kode_print":         ("", "printf"),
    "kode_rest":          ("rest", "begin"),
    "kode_screen_new":    ("screen", "show"),
    "kode_file_delete":   ("file", "remove"),
    "kode_pin_power_3v3": ("header", "power3v3"),
    "kode_pin_power_5v":  ("header", "power5v"),
    "kode_crowd_bounce_off": ("kode_node_t", "bounceOff"),
    "kode_screen_burst_from": ("screen", "burst"),
}

# The functions whose method shares its name with another's, an overload told
# apart by the type it takes: ball.bounceOff(bat) is kode_node_bounce_off() and
# ball.bounceOff(bricks) kode_crowd_bounce_off(); Kode.screen.burst(caught)
# is kode_screen_burst_from(), Kode.screen.burst(x, y) the point's. Two methods of one name that
# take the same types, or a line that names no function, stop the run.
OVERLOADED = ("kode_crowd_bounce_off", "kode_screen_burst_from")

# The functions with a second method that takes one value for two of their
# parameters, as function -> (the value's name, the parameters it is passed
# as): moveWithPad(260) is moveWithPad(260, 260). A line that names no
# function or a parameter it lacks stops the run.
BOTH_WAYS = {
    "kode_node_move_with_pad": ("speed", ("x", "y")),
}

# The functions with no method, as function -> what a sketch uses instead.
# Arduino's own pin calls already reach the header by the same GPIO numbers
# kode_pin_*() takes, so a method would only say it twice. kode_random(1, 6) includes 6 where
# Arduino's random(1, 6) stops at 5. The rest are Arduino's own calls again.
LEFT_OUT = {
    "kode_delay":           "Arduino's delay()",
    "kode_uptime_ms":       "Arduino's millis()",
    "kode_random":          "Arduino's random()",
    "kode_pin_write":       "Arduino's digitalWrite()",
    "kode_pin_read":        "Arduino's digitalRead()",
    "kode_pin_read_analog": "Arduino's analogRead()",
    "kode_pin_write_pwm":   "Arduino's analogWrite()",
}

# The groups with no method, every function of the group, as group -> what a
# sketch uses instead: Arduino's own buses do the job.
LEFT_OUT_GROUPS = {
    "i2c":  "Arduino's Wire",
    "spi":  "Arduino's SPI",
    "uart": "Arduino's Serial1",
}

# An event's name, kode_event_<name>(void) answering const char *, has no
# method either: Kode.event.wifiConnected() in an if reads as a question and is
# always true. A sketch names the event by its constant KODE_EVENT_<NAME>,
# which kode.h defines as the call.
EVENT_NAME = re.compile(r"kode_event_([a-z0-9_]+)")
EVENT_NAME_RETURN = "const char *"

# The defaults of trailing parameters that are NULL, or one plain value, in the
# common case, as function -> {parameter: the default as C++ text}. kode.h
# allows NULL for each NULL given.
DEFAULTS = {
    "kode_event_wait":           {"out": "nullptr"},
    "kode_audio_stream_write":   {"taken": "nullptr"},
    "kode_audio_record_samples": {"frames": "nullptr"},
    "kode_audio_mic_read":       {"got": "nullptr"},
    "kode_wifi_connect":         {"ssid": "nullptr", "password": "nullptr"},
    "kode_http_get":             {"headers": "nullptr"},
    "kode_http_post":            {"headers": "nullptr"},
    "kode_http_get_range":       {"headers": "nullptr"},
    "kode_rest":                 {"wake": "nullptr"},
    "kode_touch_read":           {"x": "nullptr", "y": "nullptr"},
    "kode_screen_new":           {"title": "nullptr"},
    "kode_screen_make":          {"title": "nullptr"},
    "kode_screen_add_value":     {"unit": "nullptr"},
    "kode_screen_burst":         {"color": "KODE_YELLOW"},
    "kode_screen_burst_from":    {"color": "KODE_YELLOW"},
}

# The narrow integers a method takes as int32_t, as C type -> (the function
# that fits a number into its range, its smallest value, its largest), in the
# order the header defines them. A number a sketch passes from a variable
# would otherwise wrap with no word: setBrightness(256) would ask for 0.
NARROW = {
    "uint8_t":  ("kode_arduino_fit_u8", "0", "UINT8_MAX"),
    "uint16_t": ("kode_arduino_fit_u16", "0", "UINT16_MAX"),
    "int8_t":   ("kode_arduino_fit_i8", "INT8_MIN", "INT8_MAX"),
    "int16_t":  ("kode_arduino_fit_i16", "INT16_MIN", "INT16_MAX"),
}
WIDE = "int32_t"  # What a method declares a narrow integer as.

# The format a text alone or an object's text is shown with, so a '%' in it is shown, not read.
AS_IT_IS = '"%s"'

CPP_KEYWORDS = frozenset("""
    alignas alignof and and_eq asm auto bitand bitor bool break case catch char
    char8_t char16_t char32_t class compl concept const consteval constexpr
    constinit const_cast continue co_await co_return co_yield decltype default
    delete do double dynamic_cast else enum explicit export extern false float
    for friend goto if inline int long mutable namespace new noexcept not
    not_eq nullptr operator or or_eq private protected public register
    reinterpret_cast requires return short signed sizeof static static_assert
    static_cast struct switch template this thread_local throw true try typedef
    typeid typename union unsigned using virtual void volatile wchar_t while
    xor xor_eq
""".split())

COMMENT = re.compile(r"/\*.*?\*/", re.S)
PROTOTYPE = re.compile(
    r"\n(?P<ret>[A-Za-z_][\w \*]*?)\b(?P<name>kode_[a-z0-9_]+)\s*"
    r"\((?P<params>[^;{}()]*)\)\s*(?:KODE_PRINTF_FORMAT\([^)]*\))?\s*;")
PARAM = re.compile(r"(?P<type>.*?)(?P<name>[A-Za-z_]\w*)")
STRUCT_TYPE = re.compile(r"^\}\s*(kode_[a-z0-9_]+_t)\s*;", re.M)
CALLBACK_TYPE = re.compile(r"^typedef\s[^;]*\(\*(kode_[a-z0-9_]+_t)\)", re.M)
SCALAR_TYPE = re.compile(r"^typedef\s+[A-Za-z_][\w ]*\s(kode_[a-z0-9_]+_t)\s*;", re.M)
NAMED_TYPE = re.compile(r"\bkode_[a-z0-9_]+_t\b")
DIRECTIVE = re.compile(r"^[ \t]*#(?:[^\n]*\\\n)*[^\n]*", re.M)
CALL = re.compile(r"\b(kode_[a-z0-9_]+)\s*\(")
# A call named in a comment, and its closing parenthesis when it is named with no arguments.
CALL_IN_TEXT = re.compile(r"\b(kode_[a-z0-9_]+)\((\)?)")
# The words a return type may be spelled with; anything else, a macro before
# the type included, stops the run rather than be copied into the layer.
RETURN_WORD = re.compile(r"const|void|bool|char|int|float|double|size_t|u?int(?:8|16|32|64)_t|kode_[a-z0-9_]+_t")
LITERAL = re.compile(r"^#define\s+(KODE_[A-Z0-9_]+)\s+\S", re.M)
ENUM_BODY = re.compile(r"\benum\b[^{;]*\{([^}]*)\}")
ENUM_MEMBER = re.compile(r"\s*(KODE_[A-Z0-9_]+)\b")
# A cppcheck note between a function's Doxygen block and its prototype.
SUPPRESSION = re.compile(r"/\*\s*cppcheck-suppress[^\n]*\*/\s*$")
DOC_TAG = re.compile(r"^@(\w+)")
DOC_PARAM = re.compile(r"^@param(?:\[(?:in|out|in,out)\])?\s+(\w+)(\s+)")
DOC_RETURN = "@return "
INLINE_TAG = re.compile(r"(?<![\w@])@(\w+)")
INLINE_PARAM = re.compile(r"@p\s+(\w+)")
# The tags a block may hold: at the start of a line the first three, inside one the last two.
DOC_TAGS = frozenset(("brief", "param", "return"))
INLINE_TAGS = frozenset(("brief", "param", "return", "p", "c"))

Param = namedtuple("Param", "type name text")
Function = namedtuple("Function", "ret name params variadic doc", defaults=(None,))
Method = namedtuple("Method", "name fn signal both", defaults=(None, None))

OBJECT = "Kode"            # The object a sketch names.
OBJECT_CLASS = "Kode_Sdk"  # Its class: a capital after the underscore, where a group's class has kode.h's lower case.

PREAMBLE = """/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file KodeArduino.h
 * @brief kode.h in Arduino's style: its calls as methods of Kode.
 *
 * Generated by arduino/tools/gen_layer.py from kode.h. Do not edit.
 */
#ifndef KODE_ARDUINO_H_
#define KODE_ARDUINO_H_

#include "kode.h"

#define KODE_ARDUINO_NO_HANDLE 0U /**< What kode.h answers for a widget or a canvas it could not make. */
"""


def fail(msg):
    sys.exit(f"gen_layer: {msg}")


def camel(words):
    """["set", "color"] as setColor."""
    return words[0] + "".join(word.capitalize() for word in words[1:])


def pascal(words):
    """["file", "status"] as FileStatus."""
    return "".join(word.capitalize() for word in words)


def type_words(c_type):
    """kode_file_status_t as ["file", "status"]."""
    return c_type[len("kode_"):-len("_t")].split("_")


def parse_params(text, name):
    """A parameter list as ([Param], whether it ends in `...`)."""
    text = " ".join(text.split())
    if text in ("", "void"):
        return [], False
    params = []
    variadic = False
    for part in (piece.strip() for piece in text.split(",")):
        if part == "...":
            variadic = True
            continue
        found = PARAM.fullmatch(part)
        if found is None or not found.group("type").strip():
            fail(f"{name}(): cannot read the parameter '{part}'")
        params.append(Param(found.group("type").strip(), found.group("name"), part))
    return params, variadic


def blank(match):
    """A comment or a directive as spaces, its newlines kept, so every offset of the text stays."""
    return re.sub(r"[^\n]", " ", match.group(0))


def doc_blocks(text):
    """{function: the Doxygen block right above its prototype}, for every prototype that has one.

    Only whitespace and cppcheck's notes may stand between the block and the prototype.
    """
    raw = "\n" + text
    masked = "\n" + DIRECTIVE.sub(blank, COMMENT.sub(blank, text))
    blocks = {}
    for match in PROTOTYPE.finditer(masked):
        above = raw[:match.start()].rstrip()
        note = SUPPRESSION.search(above)
        while note is not None:
            above = above[:note.start()].rstrip()
            note = SUPPRESSION.search(above)
        if above.endswith("*/"):
            block = above[above.rfind("/*"):]
            if block.startswith("/**") and not block.startswith("/**<"):
                blocks[match.group("name")] = block
    return blocks


def check_return(ret, name):
    """Stop on a return type the layer cannot spell."""
    for word in ret.replace("*", " ").split():
        if RETURN_WORD.fullmatch(word) is None:
            fail(f"{name}(): cannot spell the return type '{ret}' ('{word}')")


def functions(text):
    """Every kode_*() prototype of a header, in the header's order.

    Any kode_*( left in the header outside a comment or a directive that is
    not one of them stops the run, so no call is passed over in silence.
    """
    bare = DIRECTIVE.sub("", "\n" + COMMENT.sub("", text))
    found = []
    for match in PROTOTYPE.finditer(bare):
        ret = " ".join(match.group("ret").split())
        name = match.group("name")
        check_return(ret, name)
        params, variadic = parse_params(match.group("params"), name)
        found.append(Function(ret, name, params, variadic))
    read_names = {fn.name for fn in found}
    for name in CALL.findall(bare):
        if name not in read_names:
            fail(f"{name}() is in the header but not read as a prototype: give it kode.h's usual form")
    blocks = doc_blocks(text)
    return [fn._replace(doc=blocks.get(fn.name)) for fn in found]


def place(fn):
    """Where a function goes: (owner, method). The owner is a handle's type, a group, or "" for Kode."""
    if fn.name in RENAMED:
        return RENAMED[fn.name]
    words = fn.name.split("_")[1:]
    if fn.params and fn.params[0].type in HANDLES:
        handle = fn.params[0].type
        if words[0] == "_".join(type_words(handle)):
            words = words[1:]
        return handle, camel(words)
    if len(words) == 1:
        return "", words[0]
    return words[0], camel(words[1:])


def is_event_name(fn):
    """Whether a function is an event's name: kode_event_<name>(void) answering const char *."""
    return (EVENT_NAME.fullmatch(fn.name) is not None and fn.ret == EVENT_NAME_RETURN
            and not fn.params and not fn.variadic)


def event_constant(fn):
    """The constant a sketch names an event by: kode_event_ir_received() as KODE_EVENT_IR_RECEIVED."""
    return f"KODE_EVENT_{EVENT_NAME.fullmatch(fn.name).group(1).upper()}"


def left_out(fns, text):
    """{function: what a sketch uses instead} for the functions with no method.

    A line of LEFT_OUT or LEFT_OUT_GROUPS that names nothing in the header, or
    an event's name the header defines no constant for, stops the run.
    """
    bare = COMMENT.sub("", text)
    names = {fn.name for fn in fns}
    for name in LEFT_OUT:
        if name not in names:
            fail(f"{name}() is in LEFT_OUT but is no function of the header: drop the line")
    groups = {place(fn)[0] for fn in fns}
    for group in LEFT_OUT_GROUPS:
        if group not in groups:
            fail(f"the group '{group}' is in LEFT_OUT_GROUPS but has no function in the header: drop the line")
    out = {}
    for fn in fns:
        if fn.name in LEFT_OUT:
            out[fn.name] = LEFT_OUT[fn.name]
        elif place(fn)[0] in LEFT_OUT_GROUPS:
            out[fn.name] = LEFT_OUT_GROUPS[place(fn)[0]]
        elif is_event_name(fn):
            constant = event_constant(fn)
            defined = re.compile(rf"^[ \t]*#[ \t]*define[ \t]+{constant}[ \t]+{fn.name}\(\)[ \t]*$", re.M)
            if defined.search(bare) is None:
                fail(f"{fn.name}() is an event's name but the header has no "
                     f"'#define {constant} {fn.name}()' for a sketch to name it by")
            out[fn.name] = constant
    return out


def check_defaults(fns, out):
    """Stop the run on a line of DEFAULTS the header does not bear out."""
    by_name = {fn.name: fn for fn in fns}
    for name, given in DEFAULTS.items():
        if name not in by_name:
            fail(f"{name}() is in DEFAULTS but is no function of the header: drop the line")
        if name in out:
            fail(f"{name}() is in DEFAULTS but is left out of the layer: drop the line")
        params = [param.name for param in by_name[name].params]
        for param in given:
            if param not in params:
                fail(f"{name}() has no parameter '{param}' for DEFAULTS")
        for param in by_name[name].params:
            if param.name in given and param.type in NARROW:
                fail(f"{name}(): DEFAULTS gives '{param.name}', a {param.type} the method takes as {WIDE}: "
                     f"drop the line")
        if set(params[len(params) - len(given):]) != set(given):
            fail(f"{name}(): DEFAULTS gives {', '.join(given)}, which must be its last parameters")


def check_renamed(fns):
    """Stop the run on a line of RENAMED that names no function of the header."""
    by_name = {fn.name: fn for fn in fns}
    for table, lines in (("RENAMED", RENAMED), ("OVERLOADED", OVERLOADED), ("BOTH_WAYS", BOTH_WAYS)):
        for name in lines:
            if name not in by_name:
                fail(f"{name}() is in {table} but is no function of the header: drop the line")
    for name, (_, given) in BOTH_WAYS.items():
        params = [param.name for param in by_name[name].params]
        for param in given:
            if param not in params:
                fail(f"{name}() has no parameter '{param}' for BOTH_WAYS")


def layer_functions(text):
    """A header's functions that become methods, in its order: all of them but what left_out() names."""
    fns = functions(text)
    check_renamed(fns)
    out = left_out(fns, text)
    check_defaults(fns, out)
    check_signals(fns, text)
    return [fn for fn in fns if fn.name not in out]


def check_signals(fns, text):
    """Stop the run on a signal of kode.h with no on<Signal>() method, or a line of SIGNALS kode.h does not bear out."""
    names = {fn.name for fn in fns}
    if SIGNAL_CALL not in names:
        return
    found = set(SIGNAL_CONSTANT.findall(COMMENT.sub("", text)))
    tabled = {constant for _, constant, _ in SIGNALS}
    for constant in sorted(found - tabled):
        fail(f"{constant} is a signal of the header with no method: give it a line in SIGNALS")
    for constant in sorted(tabled - found):
        fail(f"{constant} is in SIGNALS but is no signal of the header: drop the line")
    methods = [method for method, _, _ in SIGNALS]
    if len(methods) != len(set(methods)):
        fail("two lines of SIGNALS name one method")
    for method, constant, classes in SIGNALS:
        for handle in classes:
            if handle not in NODE_CALLS:
                fail(f"{method}() is for {handle}, which NODE_CALLS does not name: give it a line or drop the class")
            if NODE_CALLS[handle] is not None and "connect" not in NODE_CALLS[handle]:
                fail(f"{method}() is for {handle}, which takes no connect in NODE_CALLS: add it or drop the class")


def expand(owners):
    """The layout with the node's calls on every class that stands for a node, and kode_node_connect() as its signals.

    A class takes what NODE_CALLS gives it, less what NODE_OWN leaves to its own methods; kode_node_connect()
    becomes one on<Signal>() method of SIGNALS for each class that takes it. A name NODE_CALLS or NODE_OWN gives
    that no node call bears out, a name of NODE_OWN the class has no method of its own for or that NODE_CALLS
    does not give it, a line of NODE_OWN for the node itself, or a handle either names kode.h has no class for,
    stops the run, as does a node call that would share a name with a class's own method.
    """
    node = owners.get(NODE_HANDLE)
    if node is None:
        return owners
    calls = {method.name for method in node}
    for table, lines in (("NODE_CALLS", NODE_CALLS), ("NODE_OWN", NODE_OWN)):
        for handle, given in lines.items():
            if handle not in HANDLES:
                fail(f"{table} names {handle}, which is no handle of HANDLES: drop the line")
            for name in given or ():
                if name not in calls:
                    fail(f"{table} gives {handle} '{name}', which is no node call of kode.h: drop it")
    for handle, given in NODE_OWN.items():
        if handle == NODE_HANDLE:
            fail(f"NODE_OWN names {HANDLES[handle]}, whose methods are the node calls themselves: drop the line")
        if handle not in NODE_CALLS:
            fail(f"NODE_OWN names {HANDLES[handle]}, which NODE_CALLS gives no node call: drop the line")
        own = {method.name for method in owners.get(handle, [])}
        for name in given:
            if NODE_CALLS[handle] is not None and name not in NODE_CALLS[handle]:
                fail(f"NODE_OWN leaves {HANDLES[handle]} '{name}', which NODE_CALLS does not give it: drop it")
            if name not in own:
                fail(f"NODE_OWN leaves {HANDLES[handle]} '{name}' to a method of its own it has not: drop it")
    out = {owner: list(methods) for owner, methods in owners.items()}
    out[NODE_HANDLE] = []
    for handle, given in NODE_CALLS.items():
        methods = out.setdefault(handle, [])
        for method in node:
            if given is not None and method.name not in given:
                continue
            if method.name in NODE_OWN.get(handle, ()):
                continue
            if method.fn.name == SIGNAL_CALL:
                for name, constant, classes in SIGNALS:
                    if handle in classes:
                        methods.append(Method(name, method.fn, constant))
            else:
                methods.append(method)
        for index, method in enumerate(methods):
            for other in methods[:index]:
                if other.name == method.name and not overloads(other, method, handle):
                    fail(f"two calls of kode.h would both be '{method.name}' of {HANDLES[handle]}: "
                         f"take one out of NODE_CALLS")
    return out


def taken_types(method, owner):
    """The types a method declares its parameters with, the handle's aside: what tells overloads apart."""
    params = method.fn.params
    if owner in HANDLES:
        params = params[1:]
    if method.both is not None:
        params = [param for param in params if param.name not in method.both[1]] + [both_param(method)]
    return tuple(declared_type(param) for param in params)


def overloads(one, other, owner):
    """Whether two methods of one name may stand side by side: one of OVERLOADED or BOTH_WAYS, and other types taken."""
    tabled = (one.fn.name in OVERLOADED or other.fn.name in OVERLOADED
              or one.both is not None or other.both is not None)
    return tabled and taken_types(one, owner) != taken_types(other, owner)


def both_param(method):
    """The one parameter a BOTH_WAYS method takes for two: the first of the two's type, under the value's name."""
    name, given = method.both
    first = [param for param in method.fn.params if param.name == given[0]][0]
    return Param(first.type, name, f"{first.type} {name}")


def layout(fns):
    """The functions by owner, each owner's methods in kode.h's order."""
    owners = {}
    for fn in fns:
        owner, method = place(fn)
        if method in CPP_KEYWORDS:
            fail(f"{fn.name}() would be the method '{method}', a C++ keyword: name it in RENAMED")
        for param in fn.params[1:]:
            if param.type in HANDLES and param.type != NODE_HANDLE and param.type not in PASSED_HANDLES:
                fail(f"{fn.name}() takes the {param.type} '{param.name}' after its first parameter, "
                     f"and {HANDLES[param.type]} hands its value to no call: give the class a raw()")
        methods = owners.setdefault(owner, [])
        added = [Method(method, fn)]
        if fn.name in BOTH_WAYS:
            added.append(Method(method, fn, None, BOTH_WAYS[fn.name]))
        for new in added:
            for other in methods:
                if other.name == method and not overloads(other, new, owner):
                    fail(f"{fn.name}() and {other.fn.name}() would both be '{method}': name one in RENAMED")
            methods.append(new)
    for method in owners.get("", []):
        if method.name in owners:
            fail(f"{method.fn.name}() would be {OBJECT}.{method.name}, which is a group: name it in RENAMED")
    return owners


def declared_type(param):
    """The type a method declares a parameter with: a narrow integer's is int32_t, a handle's its class, any
    other kode.h's own."""
    if param.type in NARROW:
        return WIDE
    if param.type in HANDLES:
        return HANDLES[param.type]
    return param.type


def declared(param):
    """A parameter as a method declares it: uint8_t pct as int32_t pct, kode_node_t parent as KodeNode parent,
    any other as kode.h writes it."""
    if param.type in NARROW or param.type in HANDLES:
        return f"{declared_type(param)} {param.name}"
    return param.text


def passed(param):
    """A parameter as a method hands it to kode.h: a narrow integer fitted into its type's range, a handle's value."""
    if param.type in NARROW:
        return f"{NARROW[param.type][0]}({param.name})"
    if param.type in HANDLES:
        return f"{param.name}.handle"
    return param.name


def signature(ret, method, params, variadic, defaults):
    """The lines that declare one method, up to its body, a default after each parameter that has one.

    A format's arguments are taken by reference, each its own type, so an
    object that holds a text reaches kode_arduino_text() whole.
    """
    lines = []
    listed = []
    for param in params:
        if param.name in defaults:
            listed.append(f"{declared(param)} = {defaults[param.name]}")
        else:
            listed.append(declared(param))
    if variadic:
        lines.append("    template <typename First, typename... Rest>")
        listed += ["const First &first", "const Rest &...rest"]
    if not listed:
        listed = ["void"]
    lines.append(f"    {ret}{'' if ret.endswith('*') else ' '}{method}({', '.join(listed)}) const")
    return lines


def target(owner, method):
    """How a sketch names a method: Kode.led.setColor, Kode.exit, widget.setText."""
    if owner in HANDLES:
        return f"{handle_variable(owner)}.{method}"
    if owner:
        return f"{OBJECT}.{owner}.{method}"
    return f"{OBJECT}.{method}"


def spellings(owners):
    """{function: (its owner, how a sketch names its method)}, for every function of the layer."""
    spelled = {}
    for owner, methods in owners.items():
        for method in methods:
            if method.signal is None and place(method.fn)[0] == owner:
                spelled[method.fn.name] = (owner, target(owner, method.name))
    if any(method.signal for methods in owners.values() for method in methods):
        spelled[SIGNAL_CALL] = (NODE_HANDLE, target(NODE_HANDLE, "on<Signal>"))
    return spelled


def doc_text(block):
    """A Doxygen block's lines with the comment's marks taken off, the indent after `* ` kept."""
    lines = []
    for line in block[len("/**"):-len("*/")].split("\n"):
        line = line.lstrip()
        if line.startswith("*"):
            line = line[1:]
        if line.startswith(" "):
            line = line[1:]
        lines.append(line.rstrip())
    while lines and not lines[0]:
        lines.pop(0)
    while lines and not lines[-1]:
        lines.pop()
    return lines


def doc_chunks(fn, lines):
    """A block's lines as [kind, parameter, lines]: brief, param, return, text, or blank between them."""
    chunks = []
    current = None
    for line in lines:
        tag = DOC_TAG.match(line)
        if tag is not None and tag.group(1) in INLINE_TAGS - DOC_TAGS:
            tag = None
        if not line:
            chunks.append(["blank", None, [line]])
            current = None
        elif tag is not None:
            if tag.group(1) not in DOC_TAGS:
                fail(f"{fn.name}(): its Doxygen holds @{tag.group(1)}, a tag the layer's rule does not map")
            param = DOC_PARAM.match(line)
            name = None
            if param is not None:
                name = param.group(1)
            current = [tag.group(1), name, [line]]
            chunks.append(current)
        elif current is not None:
            current[2].append(line)
        else:
            current = ["text", None, [line]]
            chunks.append(current)
    for tag in INLINE_TAG.findall("\n".join(lines)):
        if tag not in INLINE_TAGS:
            fail(f"{fn.name}(): its Doxygen holds @{tag}, a tag the layer's rule does not map")
    if not chunks or chunks[0][0] != "brief" or [chunk[0] for chunk in chunks].count("brief") != 1:
        fail(f"{fn.name}(): its Doxygen does not open with its one @brief")
    named = [param.name for param in fn.params]
    for chunk in chunks:
        if chunk[0] == "param" and chunk[1] not in named:
            fail(f"{fn.name}(): its Doxygen has a @param '{chunk[1]}' the call does not take")
    return chunks


def mapped(fn, line, names, handle, taken):
    """One line of a block in the layer's names: its calls, and the parameters the method takes."""
    def call(match):
        name = match.group(1)
        if name not in names:
            return match.group(0)
        owner, spelled = names[name]
        if owner in HANDLES and not match.group(2):
            fail(f"{fn.name}(): its Doxygen names {name}() with arguments, and the layer passes the handle itself")
        return f"{spelled}({match.group(2)}"

    def param(match):
        name = match.group(1)
        if handle is not None and name == fn.params[0].name:
            return f"this {' '.join(type_words(handle))}"
        if name not in taken:
            fail(f"{fn.name}(): its Doxygen names the parameter '{name}', which the method does not take")
        return match.group(0)

    return INLINE_PARAM.sub(param, CALL_IN_TEXT.sub(call, line))


def continued(line, lead):
    """The column a tag's text starts at, for a line that carries it on."""
    found = lead.match(line)
    return " " * found.end()


def comment_lines(fn, handle, names, taken, own=None, brief=None, kinds=None):
    """A method's comment: the call's Doxygen in the layer's names, the method's own words if any after its brief.

    `brief` is the method's own first line in place of the call's, and `kinds` the chunks of the call's block it
    keeps, the brief aside: both for a method that wraps one call a way that call's own brief does not say.
    """
    if fn.doc is None:
        fail(f"{fn.name}() has no Doxygen block right above its prototype for the layer to copy")
    chunks = doc_chunks(fn, doc_text(fn.doc))
    by_name = {param.name: param for param in fn.params}
    lines = []
    for kind, name, block in chunks:
        if kind == "param" and name not in taken:
            continue
        if kinds is not None and kind != "brief" and kind not in kinds:
            continue
        if kind == "brief" and brief is not None:
            block = [f"@brief {brief}"]
        block = [mapped(fn, line, names, handle, taken) for line in block]
        if kind == "brief":
            opening = f"@brief {fn.name}(): "
            shift = " " * (len(opening) - len("@brief "))
            carried = block[1:]
            block = [opening + block[0][len("@brief "):]]
            for line in carried:
                if line:
                    line = shift + line
                block.append(line)
            if own is not None:
                block += ["", own, ""]
        elif kind == "param" and by_name[name].type in NARROW:
            _, smallest, largest = NARROW[by_name[name].type]
            block.append(f"{continued(block[0], DOC_PARAM)}An {WIDE} here, brought into "
                         f"{by_name[name].type}'s range, {smallest} to {largest}.")
        elif kind == "param" and by_name[name].type == NODE_HANDLE:
            block.append(f"{continued(block[0], DOC_PARAM)}A {HANDLES[NODE_HANDLE]} here: a node of any "
                         f"class passes as one, and {HANDLES[NODE_HANDLE]}() is 0.")
        elif kind == "return" and fn.ret in HANDLES:
            block.append(f"{' ' * len(DOC_RETURN)}A {HANDLES[fn.ret]} here, which tests false for 0.")
        lines += block
    lines = [line for index, line in enumerate(lines) if line or (index > 0 and lines[index - 1])]
    while not lines[-1]:
        lines.pop()
    out = ["    /**"]
    for line in lines:
        if line:
            out.append(f"     * {line}")
        else:
            out.append("     *")
    out.append("     */")
    return out


def format_lines(method, given, params, names, handle):
    """A format function's other two methods: a text alone, and an object that holds one, each shown as it is.

    `given` is what the call takes before the format, `params` what the
    method declares before it. A NULL text goes to kode.h as the format it
    is, so kode.h refuses it.
    """
    fn = method.fn
    ret = fn.ret
    if ret in HANDLES or "*" in ret:
        fail(f"{fn.name}() takes a format and answers '{ret}': the layer spells only a word there")
    fmt = fn.params[-1]
    taken = {param.name for param in params}
    text = Param(fmt.type, "text", f"{fmt.type}text")
    raw = f"{fn.name}({', '.join(given + ['text'])})"
    shown = f"{fn.name}({', '.join(given + [AS_IT_IS, 'text'])})"
    held = f"{fn.name}({', '.join(given + [AS_IT_IS, 'text.c_str()'])})"
    lines = [""] + comment_lines(fn, handle, names, taken,
                                 f"{fn.name}() with a text as it is: a '%' in it is shown, not read.")
    lines += signature(ret, method.name, params + [text], False, {})
    lines.append("    {")
    if ret == "void":
        lines += [
            "        if ( nullptr == text )",
            "        {",
            f"            {raw};",
            "        }",
            "        else",
            "        {",
            f"            {shown};",
            "        }",
        ]
    else:
        lines += [
            f"        {ret} answer;",
            "        if ( nullptr == text )",
            "        {",
            f"            answer = {raw};",
            "        }",
            "        else",
            "        {",
            f"            answer = {shown};",
            "        }",
            "        return answer;",
        ]
    lines.append("    }")
    listed = [declared(param) for param in params] + ["const Text &text"]
    body = f"{held};"
    if ret != "void":
        body = f"return {held};"
    lines += [""] + comment_lines(fn, handle, names, taken,
                                  f"{fn.name}() with the text an object holds, a String for one, as it is.")
    lines += [
        "    template <typename Text>",
        f"    auto {method.name}({', '.join(listed)}) const -> decltype(text.c_str(), {ret}())",
        "    {",
        f"        {body}",
        "    }",
    ]
    return lines


def signal_lines(method, handle, names):
    """An on<Signal>() method: kode_node_connect() for its constant, with the call's listener and its answer."""
    fn = method.fn
    listener = [param for param in fn.params if param.name == "fn"][0]
    ret = fn.ret
    lines = comment_lines(fn, handle, names, {listener.name},
                          brief=f"Call @p fn when this {' '.join(type_words(handle))} sends {method.signal}.",
                          kinds=("param", "return"))
    lines += [f"    {ret} {method.name}({listener.text}) const",
              "    {",
              f"        return {fn.name}(handle, {method.signal}, {listener.name});",
              "    }"]
    return lines


def both_lines(method, handle, names):
    """A BOTH_WAYS method: the call with its one value passed for each of its two parameters."""
    fn = method.fn
    value, given = method.both
    params = fn.params
    if handle:
        params = params[1:]
    args = []
    for index, param in enumerate(fn.params):
        if handle and index == 0:
            args.append("handle")
        elif param.name in given:
            args.append(value)
        else:
            args.append(passed(param))
    listed = [param for param in params if param.name not in given] + [both_param(method)]
    lines = comment_lines(fn, handle, names, {value}, own=f"@param {value} What it takes as {' and as '.join(given)}.",
                          brief=f"The same with @p {value} both ways.", kinds=("return",))
    lines += signature(fn.ret, method.name, listed, False, {})
    lines += ["    {", f"        return {fn.name}({', '.join(args)});", "    }"]
    return lines


def takes_passed(method):
    """Whether a method takes a handle of PASSED_HANDLES after its own: its body waits for that class."""
    return any(param.type in PASSED_HANDLES for param in method.fn.params[1:])


def method_lines(method, handle, names=None, later=None):
    """One method: the call's Doxygen and a body that is the call alone; a format function's two more after it.

    `names` is spellings() of the layer, for the calls a comment names; none maps no call. A method that takes
    a handle of PASSED_HANDLES is declared here and defined in `later`, after every class: the class it takes
    may stand below this one.
    """
    if names is None:
        names = {}
    if method.signal is not None:
        return signal_lines(method, handle, names)
    if method.both is not None:
        return both_lines(method, handle, names)
    if later is not None and handle and takes_passed(method):
        lines = method_lines(method, handle, names)
        opening = [index for index, line in enumerate(lines) if line.endswith(") const")][0]
        head = lines[opening].strip()
        cut = head.index(f"{method.name}(")
        later += ["", f"inline {head[:cut]}{HANDLES[handle]}::{head[cut:]}"] + [
            line[len("    "):] for line in lines[opening + 1:]]
        return lines[:opening] + [lines[opening] + ";"]
    fn = method.fn
    params = fn.params
    given = [passed(param) for param in params]
    if handle:
        params = params[1:]
        given = ["handle"] + given[1:]
    ahead = given[:-1]
    if fn.variadic:
        given += ["kode_arduino_text(first, 0)", "kode_arduino_text(rest, 0)..."]
    call = f"{fn.name}({', '.join(given)})"
    ret = HANDLES.get(fn.ret, fn.ret)
    if fn.ret in HANDLES:
        body = f"return {ret}({call});"
    elif fn.ret == "void":
        body = f"{call};"
    else:
        body = f"return {call};"
    lines = comment_lines(fn, handle, names, {param.name for param in params})
    lines += signature(ret, method.name, params, fn.variadic, DEFAULTS.get(fn.name, {}))
    lines += ["    {", f"        {body}", "    }"]
    if fn.variadic:
        lines += format_lines(method, ahead, params[:-1], names, handle)
    return lines


def takes_a_node(methods):
    """Whether a class's methods take a node after the handle, and so read that KodeNode's handle."""
    return any(param.type == NODE_HANDLE for method in methods for param in method.fn.params[1:])


def node_lines(handle, owners):
    """What makes a class's node a KodeNode for a call that takes one.

    Every other class of NODE_CALLS turns into a KodeNode by itself, so
    sprite.setParent(group) reads as it does in C; KodeNode lets a class
    whose methods take one read its handle, a group's class among them.
    """
    node = HANDLES[NODE_HANDLE]
    if handle == NODE_HANDLE:
        friends = [f"friend class {HANDLES[other]};" for other in HANDLES
                   if other != NODE_HANDLE and takes_a_node(owners.get(other, []))]
        # A group's method takes the node first, having no handle of its own: Kode.screen.burst(caught).
        friends += [f"friend class {group_class_name(group)};" for group in sorted(owners)
                    if group and group not in HANDLES
                    and any(param.type == NODE_HANDLE for method in owners[group] for param in method.fn.params)]
        width = max((len(friend) for friend in friends), default=0)
        return [f"    {friend.ljust(width)} /**< Its methods hand a {node}'s handle to kode.h. */"
                for friend in friends]
    if handle not in NODE_CALLS:
        return []
    return [
        "",
        f"    /** @brief This {' '.join(type_words(handle))} as a {node}, for a call that takes any node. */",
        f"    operator {node}(void) const",
        "    {",
        f"        return {node}(handle);",
        "    }",
    ]


def passed_lines(handle, owners):
    """The friends of a class of PASSED_HANDLES: every other class whose methods take it after their own."""
    if handle not in PASSED_HANDLES:
        return []
    friends = [f"friend class {HANDLES[other]};" for other in HANDLES
               if other != handle and any(param.type == handle for method in owners.get(other, [])
                                          for param in method.fn.params[1:])]
    width = max((len(friend) for friend in friends), default=0)
    return [f"    {friend.ljust(width)} /**< Its methods hand a {HANDLES[handle]}'s handle to kode.h. */"
            for friend in friends]


def handle_class(handle, methods, names, owners=None, later=None):
    """The class of one handle type; `owners` is the layer's layout, for what makes its node a KodeNode.

    `later` takes the definitions that wait for a class below (method_lines()).
    """
    if owners is None:
        owners = {}
    name = HANDLES[handle]
    public = node_lines(handle, owners)
    private = passed_lines(handle, owners)
    if handle == NODE_HANDLE:
        public, private = private, public + private
    lines = [
        f"/** @brief {HANDLE_BRIEFS[handle]}: the calls of kode.h that take a {handle}. */",
        f"class {name}",
        "{",
        "public:",
        "    /** @brief None yet. */",
        f"    {name}(void) : handle(KODE_ARDUINO_NO_HANDLE)",
        "    {",
        "    }",
        "",
        "    /** @brief The one kode.h answered, by name: a number is no handle. */",
        f"    explicit {name}({handle} from) : handle(from)",
        "    {",
        "    }",
        "",
        "    /** @brief Whether kode.h made it: false for none yet and for one it could not make. */",
        "    explicit operator bool(void) const",
        "    {",
        "        return KODE_ARDUINO_NO_HANDLE != handle;",
        "    }",
    ]
    lines += public
    for method in methods:
        lines.append("")
        lines += method_lines(method, handle, names, later)
    lines += ["", "private:", f"    {handle} handle; /**< What kode.h knows it by. */"] + private + ["};"]
    return lines


def fitting(owners):
    """The function that fits a number into each narrow type a method takes, in NARROW's order; none unused."""
    used = set()
    for owner, methods in owners.items():
        for method in methods:
            params = method.fn.params
            if owner in HANDLES:
                params = params[1:]
            used.update(param.type for param in params if param.type in NARROW)
    lines = []
    for c_type, (name, smallest, largest) in NARROW.items():
        if c_type not in used:
            continue
        lines += [
            "",
            "/**",
            f" * @brief A number brought into {c_type}'s range, for a call of kode.h.",
            " * @param value The number a sketch passed.",
            f" * @return value, or {smallest} below the range and {largest} above it.",
            " */",
            f"inline {c_type} {name}({WIDE} value)",
            "{",
            f"    {WIDE} fitted = value;",
            f"    if ( {smallest} > fitted )",
            "    {",
            f"        fitted = {smallest};",
            "    }",
            f"    else if ( {largest} < fitted )",
            "    {",
            f"        fitted = {largest};",
            "    }",
            "    else",
            "    {",
            "        /* In the range already. */",
            "    }",
            f"    return static_cast<{c_type}>(fitted);",
            "}",
        ]
    return lines


def texts(owners):
    """What a format's arguments go through, an object that holds a text as its characters; none with no format.

    A call passes 0 second, which picks the first where value.c_str() exists.
    Nothing names String: the core reads the layer before it declares one.
    """
    if not any(method.fn.variadic for methods in owners.values() for method in methods):
        return []
    return [
        "",
        "/**",
        " * @brief A format's argument as kode.h takes it: the characters of an object that holds a text.",
        " * @param value The argument, a String for one.",
        " * @return Its characters.",
        " */",
        "template <typename T>",
        "inline auto kode_arduino_text(const T &value, int) -> decltype(value.c_str())",
        "{",
        "    return value.c_str();",
        "}",
        "",
        "/**",
        " * @brief A format's argument as kode.h takes it: any other argument, as it is.",
        " * @param value The argument.",
        " * @return The argument.",
        " */",
        "template <typename T>",
        "inline const T &kode_arduino_text(const T &value, long)",
        "{",
        "    return value;",
        "}",
    ]


TIMER_CLASS = "KodeTimer"  # Arduino's own: a sketch's beat, which kode.h leaves to the loop.
TIMER_METHOD = "passed"


def timer_lines():
    """KodeTimer: true once each time its seconds have gone by, on kode.h's clock (the core's is declared later)."""
    return [
        "/**",
        " * @brief A beat for a sketch's loop: passed() is true once when its seconds have gone by.",
        " *",
        " * It counts from its first passed(), on kode_uptime_ms(). A period missed whole is",
        " * dropped: a late loop sees one true, never a burst of them. The layer's own; kode.h has",
        " * no timer, its loop has kode_uptime_ms().",
        " */",
        f"class {TIMER_CLASS}",
        "{",
        "public:",
        "    /**",
        "     * @brief A timer of a period.",
        "     * @param seconds The period, in seconds; 0 or less is true at every passed() after the first.",
        "     */",
        f"    explicit {TIMER_CLASS}(float seconds) : period(0U), start(0U), started(false)",
        "    {",
        "        if ( 0.0f < seconds )",
        "        {",
        "            period = static_cast<uint32_t>((seconds * 1000.0f) + 0.5f);",
        "        }",
        "    }",
        "",
        "    /**",
        "     * @brief Whether the period has gone by since it was last true, or since the first call.",
        "     * @return true when a period has gone by, once for it: periods missed whole in between",
        "     *         count as one; false at the first call.",
        "     */",
        f"    bool {TIMER_METHOD}(void)",
        "    {",
        "        const uint32_t now = kode_uptime_ms();",
        "        bool           due = false;",
        "",
        "        if ( !started )",
        "        {",
        "            started = true;",
        "            start   = now;",
        "        }",
        "        else if ( (now - start) >= period )",
        "        {",
        "            due = true;",
        "            start += period;",
        "            if ( (now - start) >= period )",
        "            {",
        "                start = now;",
        "            }",
        "        }",
        "        else",
        "        {",
        "            /* Not yet. */",
        "        }",
        "        return due;",
        "    }",
        "",
        "private:",
        "    uint32_t period;  /**< Milliseconds between two trues. */",
        "    uint32_t start;   /**< When the period running began, kode_uptime_ms(). */",
        "    bool     started; /**< passed() was called once: start holds. */",
        "};",
    ]


def group_class_name(group):
    """The class behind Kode.<group>: Kode_led. An underscore no alias of a type can hold."""
    return f"Kode_{group}"


def alias_name(c_type):
    """Arduino's spelling of a type: kode_tag_t as KodeTag."""
    return f"Kode{pascal(type_words(c_type))}"


def check_names(groups, c_types):
    """Stop the run when two names the layer declares at file scope would be one."""
    named = [(OBJECT, "the object"), (OBJECT_CLASS, "the object's class")]
    named += [(group_class_name(group), f"the class of {OBJECT}.{group}") for group in groups]
    named += [(name, f"the class of {handle}") for handle, name in HANDLES.items()]
    named += [(alias_name(c_type), f"the alias of {c_type}") for c_type in c_types]
    named += [(TIMER_CLASS, "the timer")]
    seen = {}
    for name, what in named:
        if name in seen:
            fail(f"{seen[name]} and {what} would both be {name}")
        seen[name] = what


def calls_of(group, methods):
    """What a group holds, in words: "the kode_led_*() calls", or its functions by name when RENAMED made the group."""
    names = [method.fn.name for method in methods]
    if all(name.startswith(f"kode_{group}") for name in names):
        return f"the kode_{group}_*() calls"
    listed = [f"{name}()" for name in names]
    if len(listed) == 1:
        return listed[0]
    return f"{', '.join(listed[:-1])} and {listed[-1]}"


def sentence(words):
    """Words as the start of a sentence: a capital on "the", never on a function's name."""
    if words.startswith("the "):
        return "T" + words[1:]
    return words


def group_class(group, methods, names):
    """The class behind Kode.<group>."""
    lines = [
        f"/** @brief {OBJECT}.{group}: {calls_of(group, methods)}. */",
        f"class {group_class_name(group)}",
        "{",
        "public:",
    ]
    for index, method in enumerate(methods):
        if index > 0:
            lines.append("")
        lines += method_lines(method, None, names)
    lines.append("};")
    return lines


def object_class(owners, groups, loose, names):
    """Kode_Sdk: a member per group, then the calls that belong to no group."""
    lines = [
        "/** @brief The Kode SDK: a member for each group of kode.h, and the calls of no group. */",
        f"class {OBJECT_CLASS}",
        "{",
        "public:",
    ]
    width = max(len(f"{group_class_name(group)} {group};") for group in groups)
    for group in groups:
        member = f"{group_class_name(group)} {group};"
        lines.append(f"    {member.ljust(width)} /**< {sentence(calls_of(group, owners[group]))}. */")
    for method in loose:
        lines.append("")
        lines += method_lines(method, None, names)
    lines.append("};")
    return lines


def alias_types(text, fns):
    """The types that get an alias: every one kode.h declares, and every one a call names."""
    bare = COMMENT.sub("", text)
    found = set(STRUCT_TYPE.findall(bare) + CALLBACK_TYPE.findall(bare) + SCALAR_TYPE.findall(bare))
    for fn in fns:
        found.update(NAMED_TYPE.findall(fn.ret))
        for param in fn.params:
            found.update(NAMED_TYPE.findall(param.type))
    return sorted(found - set(HANDLES))


def aliases(text, fns):
    """Arduino's spelling of each type: kode_tag_t as KodeTag."""
    rows = []
    for c_type in alias_types(text, fns):
        rows.append((f"using {alias_name(c_type)} = {c_type};", f"/**< {c_type}. */"))
    width = max(len(row[0]) for row in rows)
    return [f"{row[0].ljust(width)} {row[1]}" for row in rows]


def read(path):
    """One input of the SDK's, as text."""
    return (SDK / path).read_text(encoding="utf-8")


def sdk_functions():
    """kode.h's functions that become methods."""
    return layer_functions(read(HEADER))


def left_out_lines():
    """A comment that lists what the layer leaves out and what a sketch uses instead."""
    text = read(HEADER)
    fns = functions(text)
    out = left_out(fns, text)
    rows = [(f"kode_{group}_*()", instead) for group, instead in LEFT_OUT_GROUPS.items()]
    rows += [(f"{fn.name}()", out[fn.name]) for fn in fns
             if fn.name in out and place(fn)[0] not in LEFT_OUT_GROUPS]
    width = max(len(row[0]) for row in rows)
    lines = ["/* Left out of the layer, with what a sketch uses instead:"]
    lines += [f" *   {row[0].ljust(width)}  {row[1]}" for row in rows]
    lines.append(" */")
    return lines


def owners_of_the_sdk():
    """The layout of kode.h's functions, the node's calls on every class that stands for a node."""
    return expand(layout(sdk_functions()))


def header():
    """KodeArduino.h."""
    text = read(HEADER)
    owners = owners_of_the_sdk()
    names = spellings(owners)
    groups = [owner for owner in owners if owner and owner not in HANDLES]
    check_names(groups, alias_types(text, sdk_functions()))
    lines = PREAMBLE.rstrip("\n").split("\n") + fitting(owners) + texts(owners) + [""]
    lines += left_out_lines() + [""]
    lines += ["/* ---- Types ---- */", ""] + aliases(text, sdk_functions()) + [""]
    lines += ["/* ---- Handles ---- */", ""]
    lines += [f"class {HANDLES[handle]}; /**< Declared ahead: a method may take or answer one defined below. */"
              for handle in HANDLES]
    later = []
    for handle in HANDLES:
        if handle not in owners:
            fail(f"no function of kode.h takes a {handle}: drop it from HANDLES")
        lines += [""] + handle_class(handle, owners[handle], names, owners, later)
    if later:
        lines += ["", "/* The methods that take a handle of a class defined after their own. */"] + later
    lines += ["", "/* ---- Arduino's own ---- */", ""] + timer_lines()
    lines += ["", "/* ---- Groups ---- */"]
    for group in groups:
        lines += [""] + group_class(group, owners[group], names)
    lines += ["", "/* ---- Kode ---- */", ""]
    lines += object_class(owners, groups, owners.get("", []), names)
    lines += ["", f"inline {OBJECT_CLASS} {OBJECT}; /**< The SDK, as a sketch names it. */", "",
              "#endif /* KODE_ARDUINO_H_ */", ""]
    return "\n".join(lines)


def enum_members(text):
    """The members of a header's enums, which a sketch writes as it writes a #define's name."""
    members = set()
    for body in ENUM_BODY.findall(COMMENT.sub("", text)):
        for item in body.split(","):
            found = ENUM_MEMBER.match(item)
            if found is not None:
                members.add(found.group(1))
    return members


def keywords():
    """keywords.txt: what the Arduino editor colours."""
    text = read(HEADER)
    colors = read(COLORS_HEADER)
    owners = owners_of_the_sdk()
    bare = COMMENT.sub("", text)
    types = {OBJECT, TIMER_CLASS} | set(HANDLES.values())
    for c_type in alias_types(text, sdk_functions()):
        types.add(alias_name(c_type))
    methods = set()
    for owner, listed in owners.items():
        if owner and owner not in HANDLES:
            methods.add(owner)
        methods.update(method.name for method in listed)
    methods.add(TIMER_METHOD)
    literals = set(LITERAL.findall(bare)) | set(LITERAL.findall(COMMENT.sub("", colors))) | enum_members(text)
    lines = []
    for kind, names in (("KEYWORD1", types), ("KEYWORD2", methods), ("LITERAL1", literals)):
        lines += [f"{name}\t{kind}" for name in sorted(names)]
        lines.append("")
    return "\n".join(lines)


def call_lines(owner, method):
    """One method of the layer called with a zero for each argument."""
    fn = method.fn
    params = fn.params
    if owner in HANDLES:
        params = params[1:]
    if method.signal is not None:
        params = [param for param in params if param.name == "fn"]
    if method.both is not None:
        params = [param for param in params if param.name not in method.both[1]] + [both_param(method)]
    zeros = ", ".join(f"zero<{declared_type(param)}>()" for param in params)
    cast = ""
    if fn.ret != "void":
        cast = "(void)"
    return [f"    {cast}{target(owner, method.name)}({zeros});"]


def handle_variable(handle):
    """The sketch's variable for a handle's class: KodeWidget as widget."""
    return HANDLES[handle][len("Kode"):].lower()


def all_calls(name):
    """A sketch that names every method of the layer once, from a function no call reaches at run time."""
    owners = owners_of_the_sdk()
    lines = [
        "/* SPDX-License-Identifier: GPL-3.0-or-later */",
        "/**",
        f" * @file {name}",
        " * @brief Every method of the Kode layer once: linked, and never called. It includes nothing,",
        " * as a sketch does: the board brings the layer.",
        " *",
        " * Generated by arduino/tools/gen_layer.py --all-calls from kode.h. Do not edit.",
        " */",
        "",
        "/** @brief A zero of any type: the argument of every call below. */",
        "template <typename T>",
        "static T zero(void);",
        "",
        "static volatile bool s_never = false; /**< Never true, and the compiler cannot know it. */",
        "",
        "/** @brief Every method of the layer once. */",
        "static void all_calls(void)",
        "{",
    ]
    for handle in HANDLES:
        lines.append(f"    {HANDLES[handle]} {handle_variable(handle)};")
    lines.append(f"    {TIMER_CLASS} timer(1.0f);")
    lines.append("")
    ordered = list(HANDLES) + [owner for owner in owners if owner and owner not in HANDLES] + [""]
    for owner in ordered:
        for method in owners.get(owner, []):
            lines += call_lines(owner, method)
    lines.append(f"    (void)timer.{TIMER_METHOD}();")
    # zero() is defined below all_calls(): Arduino writes its prototypes above the first function a
    # sketch defines, and there they would cut a template header from its function.
    lines += [
        "}",
        "",
        "template <typename T>",
        "static T zero(void)",
        "{",
        "    return T{};",
        "}",
        "",
        "void setup(void)",
        "{",
        "    if ( s_never )",
        "    {",
        "        all_calls();",
        "    }",
        "}",
        "",
        "void loop(void)",
        "{",
        "}",
        "",
    ]
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    what = ap.add_mutually_exclusive_group()
    what.add_argument("--check", action="store_true",
                      help="write nothing; exit 1 when a file on disk is not what kode.h says")
    what.add_argument("--all-calls", type=Path, metavar="FILE",
                      help="write a sketch that names every method of the layer once")
    args = ap.parse_args()
    for needed in INPUTS:
        if not (SDK / needed).is_file():
            fail(f"{SDK / needed} is not there: is {SDK} a kode-sdk checkout?")
    if args.all_calls is not None:
        args.all_calls.parent.mkdir(parents=True, exist_ok=True)
        args.all_calls.write_text(all_calls(args.all_calls.name), encoding="utf-8")
        print(f"wrote {args.all_calls}")
        return 0
    outputs = [(LIBRARY / OUT_HEADER, header()), (LIBRARY / OUT_KEYWORDS, keywords())]
    if args.check:
        stale = False
        for path, text in outputs:
            rel = path.relative_to(SDK)
            if not path.exists() or path.read_text(encoding="utf-8") != text:
                print(f"{rel} is stale: run arduino/tools/gen_layer.py")
                stale = True
            else:
                print(f"{rel} matches kode.h")
        return 1 if stale else 0
    for path, text in outputs:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
        print(f"wrote {path.relative_to(SDK)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
