# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# PlatformIO pre-build script: gzips every file of web/ into web_assets.h, one PROGMEM array per file, for
# src/web.cpp to serve. The header is generated under the build directory ($BUILD_DIR/web_assets), not in src/: it is
# build output, so it stays out of the source tree (and out of the "-dirty" mark of tools/build_id.py), and every
# environment gets its own. It is rewritten only when its content changes, so web.cpp is recompiled only when web/ has
# changed. The build fails if the gzipped files take more than BUDGET bytes (BUDGET_TELEMETRY with MSB_TELEMETRY).
# Only code is packed (strip below): the sources keep their comments and layout, the flash does not. The one exception is
# the licence comment at the start of each file, which check_web.py requires in the shipped bytes. Newlines that carry
# meaning stay: in JavaScript (automatic semicolon insertion, ECMA-262 12.10) and in HTML (white space between text and
# elements). No minifier from outside: PlatformIO runs this with nothing but the Python standard library.
# The gzip streams have no time stamp and no file name (RFC 1952: MTIME 0, FLG 0), so the same sources give the same
# bytes. Also imported by test/native/check_web.py.
import os
import re
import shutil
import struct
import sys
import zlib

# The pages live in flash and are sent from there, so their size costs flash and update room, not RAM. tools/gzip_fw.py
# checks after the build that the image with them still fits the update room.
BUDGET = 32768
BUDGET_TELEMETRY = 36 * 1024  # the pages of a build with MSB_TELEMETRY (4 MB of flash; web_ui.py has the RTL limit)
TYPES = {".html": "text/html; charset=utf-8", ".css": "text/css; charset=utf-8",
         ".js": "text/javascript; charset=utf-8"}


LICENCE = "Licensed under"

# What a page shows only in a build with MSB_TELEMETRY (platformio.ini): whole lines, the two marks included.
TELEMETRY = re.compile(rb"^[ \t]*//telemetry:begin\n.*?^[ \t]*//telemetry:end\n", re.M | re.S)

# JavaScript: words after which a "/" begins a regular expression, words that are a name or an operator depending on
# where they stand (a "/" behind them is refused), and the words whose closing ")" may be followed by either.
REGEX_AFTER = {"return", "typeof", "case", "delete", "void", "throw", "new", "in", "instanceof", "else", "do"}
UNDECIDED = {"of", "yield", "await"}
CONTROL = {"if", "while", "for", "with", "await"}
OPERATORS = set("=(,:[!&|?{;+-*%<>^~/")


def js_quoted(text, i):
    """The end of the string that starts at i."""
    j = i + 1
    while j < len(text) and text[j] != text[i]:
        if text[j] == "\n" or (text[j] == "\\" and text[j + 1:j + 2] in ("\n", "")):
            break
        j += 2 if text[j] == "\\" else 1
    if text[j:j + 1] != text[i]:
        raise ValueError("unterminated or continued string")
    return j + 1


def js_regex(text, i):
    """The end of the regular expression literal that starts at i, without its flags."""
    j = i + 1
    in_class = False
    while j < len(text) and text[j] != "\n":
        if text[j] == "\\":
            if text[j + 1:j + 2] in ("\n", ""):
                break
            j += 2
            continue
        if text[j] == "/" and not in_class:
            return j + 1
        in_class = text[j] == "[" or (in_class and text[j] != "]")
        j += 1
    raise ValueError("unterminated regular expression")


def strip_js(text):
    """Comments, indentation, trailing blanks and empty lines go. Every other newline stays, and so do the blanks
    inside a line: no line is joined with another."""
    for bad, why in (("`", "a backquote (template literals are not handled)"), ("\u2028", "U+2028"),
                     ("\u2029", "U+2029")):
        if bad in text:
            raise ValueError(why)
    licence = ""
    out = []
    i = 0
    before = last = ""  # the two tokens before this one: a word, a punctuator, or "0" for any literal
    parens = []  # for each open "(": whether it follows one of CONTROL
    control_closed = False
    while i < len(text):
        c = text[i]
        two = text[i:i + 2]
        token = None
        if two in ("//", "/*"):
            if two == "//":
                end = text.find("\n", i)
                end = len(text) if end < 0 else end
            else:
                end = text.find("*/", i + 2)
                if end < 0:
                    raise ValueError("unterminated comment")
                end += 2
            comment = text[i:end]
            if not licence and not last and LICENCE in comment:
                licence = comment.rstrip() + "\n"
            elif two == "/*":
                # A comment that holds a newline counts as one (ECMA-262 12.4).
                out.append("\n" if "\n" in comment else " ")
            i = end
            continue
        if c in " \t\n\f\v":
            end = i + 1
        elif c in "\"'":
            end = js_quoted(text, i)
            token = "0"
        elif c == "/":
            property_name = before == "."
            if last == "}" or (last == ")" and control_closed) or last in ("++", "--") or (
                    last in UNDECIDED and not property_name):
                raise ValueError("a \"/\" after %r may be a division or a regular expression" % last)
            if last == "" or last[-1] in OPERATORS or (last in REGEX_AFTER and not property_name):
                end = js_regex(text, i)
                while end < len(text) and text[end].isalnum():
                    end += 1
                token = "0"
            else:
                end = i + 1
                token = "/"
        elif c.isalnum() or c in "_$" or (ord(c) > 127 and not c.isspace() and c != "\ufeff"):
            end = i + 1
            while end < len(text) and (text[end].isalnum() or text[end] in "_$"):
                end += 1
            token = text[i:end]
            if token[0].isdigit():
                token = "0"
        elif text.startswith("<!--", i) or (text.startswith("-->", i)
                                            and not text[text.rfind("\n", 0, i) + 1:i].strip()):
            raise ValueError("an HTML-like comment")
        elif two in ("++", "--"):
            end = i + 2
            token = two
        elif c in "=(,:[!&|?{};+-*%<>^~.)]":
            end = i + 1
            token = c
            if c == "(":
                parens.append(last in CONTROL and before != ".")
            elif c == ")":
                if not parens:
                    raise ValueError("\")\" without \"(\"")
                control_closed = parens.pop()
        else:
            raise ValueError("unexpected character %r" % c)
        out.append(text[i:end])
        if token is not None:
            before, last = last, token
        i = end
    lines = (line.strip(" \t\f\v") for line in "".join(out).split("\n"))
    return licence + "\n".join(line for line in lines if line)


def css_tokens(text):
    """(licence comment or "", the rest as a list in which None is a run of white space)."""
    licence = ""
    tokens = []
    i = 0
    while i < len(text):
        c = text[i]
        if text.startswith("/*", i):
            end = text.find("*/", i + 2)
            if end < 0:
                raise ValueError("unterminated comment")
            end += 2
            if not licence and not any(tokens) and LICENCE in text[i:end]:
                licence = text[i:end] + "\n"
            elif not (i == 0 or text[i - 1] in " \t\r\n\f" or end == len(text) or text[end] in " \t\r\n\f"):
                # Taking it out would join what stands on its two sides, and a space would change a selector.
                raise ValueError("a comment with no blank on either side")
            i = end
            continue
        if c in " \t\r\n\f":
            if not tokens or tokens[-1] is not None:
                tokens.append(None)
            i += 1
            continue
        end = i + 1
        if c in "\"'":
            while end < len(text) and text[end] not in (c, "\n"):
                end += 2 if text[end] == "\\" else 1
            if text[end:end + 1] != c:
                raise ValueError("unterminated string")
            end += 1
        elif text[i:i + 4].lower() == "url(" and text[i + 4:].lstrip()[:1] not in ("\"", "'"):
            end = text.find(")", i) + 1
            if not end:
                raise ValueError("unterminated url(")
        elif c == "\\":
            raise ValueError("a backslash outside a string")
        tokens.append(text[i:end])
        i = end
    return licence, tokens


def strip_css(text):
    """Comments go and each run of white space becomes one space. That space goes too next to "{", "}" and ";", and in
    a block of declarations after ":" and ","; never before ":" or "(", nor around "+" or "-"."""
    licence, tokens = css_tokens(text)
    out = []
    blocks = []  # for each open "{": whether it holds declarations
    statement = ""  # what was written since the last "{", "}" or ";"
    space = False
    for token in tokens:
        if token is None:
            space = True
            continue
        if space and out and token not in ("{", "}", ";") and out[-1] not in ("{", "}", ";"):
            gone = False
            if blocks and blocks[-1] and out[-1] in (":", ","):
                # In the value of a custom property the blanks are part of the value; only the leading one goes.
                gone = not statement.startswith("--") or (out[-1] == ":" and statement.count(":") == 1)
            if not gone:
                out.append(" ")
                statement += " "
        space = False
        if token == "{":
            if blocks and blocks[-1]:
                raise ValueError("a block inside a block of declarations")
            blocks.append(not statement.startswith("@") or statement.startswith(("@font-face", "@page")))
            statement = ""
        elif token == "}":
            if not blocks:
                raise ValueError("\"}\" without \"{\"")
            blocks.pop()
            statement = ""
        elif token == ";":
            statement = ""
        else:
            statement += token
        out.append(token)
    if blocks:
        raise ValueError("unterminated block")
    return licence + "".join(out)


# A comment, the document type, a tag with its attributes as they are (a quoted value may hold ">"), or text.
HTML_PART = re.compile(r"""<!--(?P<comment>(?:(?!-->)[\s\S])*)-->
    |(?P<doctype><!(?i:doctype)[^>]*>)
    |(?P<tag></?[A-Za-z](?:=[ \t\r\n\f]*(?:"[^"]*"|'[^']*')|[^>=]|=(?![ \t\r\n\f]*["']))*>)
    |(?P<text>[^<]+|<(?![!?/A-Za-z]))""", re.X)


def strip_html(text):
    """Comments go, and each run of white space between text and elements becomes one newline if it holds one, else
    one space. Nothing inside a tag is touched."""
    out = []
    run = []  # the text since the last tag, without the comments in it
    licence = False
    inline = False  # inside <script src=...></script>
    i = 0

    def flush():
        joined = "".join(run)
        del run[:]
        if inline and joined.strip(" \t\r\n\f"):
            raise ValueError("an inline script")
        return re.sub(r"[ \t\r\n\f]+", lambda m: "\n" if "\n" in m.group(0) else " ", joined)

    while i < len(text):
        part = HTML_PART.match(text, i)
        if part is None:
            raise ValueError("markup that is not handled: %r" % text[i:i + 30])
        i = part.end()
        if part.group("text") is not None:
            run.append(part.group("text"))
        elif part.group("comment") is not None:
            if not licence and LICENCE in part.group("comment") and all(p.startswith("<!") for p in out if p.strip()):
                licence = True
                out.append(flush())
                out.append(part.group(0))
        else:
            out.append(flush())
            tag = part.group(0)
            word = re.match(r"</?([A-Za-z][^ \t\r\n\f/>]*)", tag)
            word = word.group(1).lower() if word else ""
            if word in ("pre", "textarea", "style"):
                raise ValueError("<%s>: its white space or content is not handled" % word)
            if word == "script":
                inline = not tag.startswith("</")
                if inline and not re.search(r"[ \t\r\n\f]src[ \t\r\n\f]*=", tag):
                    raise ValueError("an inline script")
            out.append(tag)
    out.append(flush())
    return "".join(out).strip(" \t\r\n\f")


STRIP = {".js": strip_js, ".css": strip_css, ".html": strip_html}


def strip(name, data):
    """data with everything that is not code left out, but for the licence comment. Raises ValueError for what cannot
    be told apart safely."""
    try:
        text = data.decode("utf-8").replace("\r\n", "\n")
        if "\r" in text:
            raise ValueError("a lone carriage return")
        return STRIP[os.path.splitext(name)[1]](text).encode("utf-8")
    except ValueError as error:
        raise ValueError("web/%s: %s" % (name, error))


def pack(data):
    """One gzip member: deflate level 9, MTIME 0, XFL 2 (best), OS 255 (unknown)."""
    deflate = zlib.compressobj(9, zlib.DEFLATED, -15)
    body = deflate.compress(data) + deflate.flush()
    head = struct.pack("<BBBBIBB", 0x1F, 0x8B, 8, 0, 0, 2, 255)
    return head + body + struct.pack("<II", zlib.crc32(data), len(data) & 0xFFFFFFFF)


def symbol(name):
    """app.css -> app_css"""
    return name.replace(".", "_")


def generate(web_dir, telemetry=True):
    """The text of web_assets.h for the files of web_dir, and the total size of the gzipped files. Without telemetry
    the blocks of TELEMETRY are left out."""
    names = sorted(n for n in os.listdir(web_dir) if not n.startswith("."))
    total = 0
    version = 0
    arrays = []
    for name in names:
        kind = TYPES.get(os.path.splitext(name)[1])
        if kind is None:
            raise ValueError("web/%s: no content type for this kind of file" % name)
        with open(os.path.join(web_dir, name), "rb") as source:
            data = source.read()
        if not telemetry:
            data = TELEMETRY.sub(b"", data.replace(b"\r\n", b"\n"))
        packed = pack(strip(name, data))
        total += len(packed)
        version = zlib.crc32(name.encode() + packed, version)
        rows = [",".join("0x%02x" % b for b in packed[i:i + 16]) for i in range(0, len(packed), 16)]
        arrays.append('static const char WEB_%s_TYPE[] PROGMEM = "%s";\n'
                      "static const uint8_t WEB_%s[] PROGMEM = {\n%s};\n"
                      % (symbol(name), kind, symbol(name), ",\n".join(rows)))
    head = ("// Generated from web/ by tools/web_embed.py: do not edit.\n"
            "#pragma once\n#include <Arduino.h>\n"
            '#define WEB_ASSETS_HASH "%08x"  // changes with any file of web/\n' % version)
    return head + "".join(arrays), total


def write_if_changed(path, text):
    """False if the file already holds text."""
    if os.path.exists(path):
        with open(path, "r") as old:
            if old.read() == text:
                return False
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as out:
        out.write(text)
    return True


def signed_pages(project_dir, build_dir):
    """A copy of web/ with the update page of the signed builds (tools/web_online.py)."""
    sys.path.insert(0, os.path.join(project_dir, "tools"))
    sys.dont_write_bytecode = True
    import web_online

    web = os.path.join(build_dir, "web_online")
    shutil.rmtree(web, ignore_errors=True)
    shutil.copytree(os.path.join(project_dir, "web"), web, ignore=shutil.ignore_patterns(".*"))
    web_online.adapt(web, "4m")
    return web


def build(env):
    out_dir = os.path.join(env.subst("$BUILD_DIR"), "web_assets")
    defines = env.ParseFlags(env.get("BUILD_FLAGS", [])).get("CPPDEFINES", [])
    web = os.path.join(env.subst("$PROJECT_DIR"), "web")
    if "MSB_ONLINE_UPDATE" in defines:
        web = signed_pages(env.subst("$PROJECT_DIR"), env.subst("$BUILD_DIR"))
    telemetry = "MSB_TELEMETRY" in defines
    text, total = generate(web, telemetry)
    budget = BUDGET_TELEMETRY if telemetry else BUDGET
    print("web pages: %d bytes gzipped (at most %d)" % (total, budget))
    if total > budget:
        sys.stderr.write("web pages exceed the budget\n")
        env.Exit(1)
    write_if_changed(os.path.join(out_dir, "web_assets.h"), text)
    env.Append(CPPPATH=[out_dir])


if "Import" in globals():  # run by PlatformIO; without it the file is only imported for generate()
    Import("env")  # noqa: F821  (provided by PlatformIO)
    build(env)  # noqa: F821
