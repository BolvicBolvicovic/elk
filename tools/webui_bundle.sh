#!/bin/sh
# Builds the web UI page from its sources: src/webui/index.html (the markup) with its stylesheet,
# scripts and fragments inlined, minified, on stdout. The Makefile turns the result into
# src/webui/page_data.h. POSIX sh and awk only, so every build host (Linux, MinGW cross, MSYS2,
# Emscripten) can run it, and the output depends on the source bytes alone (reproducible builds).
#
#   webui_bundle.sh INDEX_HTML > page.html
#
# Directives in the HTML, each alone on its line (paths relative to the directory of INDEX_HTML):
#   <link rel="stylesheet" href="F">   becomes <style>F</style>
#   <script src="F"></script>          consecutive ones become one <script> whose body is the files
#                                      in order inside one "use strict" function, so the names a
#                                      module declares at its top level stay out of the global scope
#   <!--#include file="F" -->          the markup of F, read as HTML (directives included)
#
# Minifying is line-based and conservative: every line loses its indentation and trailing blanks,
# empty lines go, and so do comments that start a line (HTML <!-- -->, CSS and JS /* */, JS //).
# Line breaks stay, so JavaScript's automatic semicolons and HTML whitespace keep their meaning, and
# a comment after code stays, so no tokenizer is needed. What this could break is refused instead:
# a JS line with an odd number of backticks (a template literal spanning lines), a line ending in a
# backslash (a continued string), a /* comment after code that does not end on its line, "</script"
# in a script or "</style" in a stylesheet, an HTML comment spanning lines, and inline <script>,
# <style>, <pre> or <textarea> in the markup.
set -eu

[ $# -eq 1 ] || { echo "usage: $0 INDEX_HTML" >&2; exit 2; }
[ -r "$1" ] || { echo "webui_bundle: cannot read $1" >&2; exit 1; }

LC_ALL=C awk -v dir="$(dirname "$1")" '
function fail(msg) {
	if (!failed)
		printf "webui_bundle: %s: %s\n", where, msg | "cat 1>&2"
	failed = 1
	exit 1
}
function trim(s) {
	sub(/^[ \t\r]+/, "", s)
	sub(/[ \t\r]+$/, "", s)
	return s
}
# The file named by attribute name="..." of directive s.
function path_of(s, name,   v) {
	match(s, name "=\"[^\"]+\"")
	v = substr(s, RSTART + length(name) + 2, RLENGTH - length(name) - 3)
	if (v ~ /^\// || v ~ /(^|\/)\.\.(\/|$)/)
		fail("path outside the web UI sources: " v)
	return dir "/" v
}
# Feeds every line of file f to html() or code().
function inline_file(f, kind,   line, n, r, saved) {
	if (++depth > 8)
		fail("includes nested too deep")
	saved = where
	n = 0
	incomment = 0
	while ((r = (getline line < f)) > 0) {
		n++
		where = f ":" n
		if (kind == "html")
			html(line)
		else
			code(line, kind)
	}
	if (r < 0) {
		where = saved
		fail("cannot read " f)
	}
	close(f)
	if (incomment)
		fail("unterminated /* comment")
	where = saved
	depth--
}
function close_bundle() {
	if (!bundle)
		return
	print "}());"
	print "</script>"
	bundle = 0
}
# One line of CSS (kind "css") or JavaScript (kind "js").
function code(s, kind,   i, end, rest) {
	if (incomment) {
		i = index(s, "*/")
		if (!i)
			return
		s = substr(s, i + 2)
		incomment = 0
	}
	s = trim(s)
	while (substr(s, 1, 2) == "/*") {
		i = index(substr(s, 3), "*/")
		if (!i) {
			incomment = 1
			return
		}
		s = trim(substr(s, i + 4))
	}
	if (s == "" || (kind == "js" && substr(s, 1, 2) == "//"))
		return
	if (s ~ /\\$/)
		fail("a line ending in a backslash (a string continued on the next line)")
	rest = s
	while ((i = index(rest, "/*"))) {
		rest = substr(rest, i + 2)
		if (!(i = index(rest, "*/")))
			fail("a /* comment after code must end on its line")
		rest = substr(rest, i + 2)
	}
	if (kind == "js" && gsub(/`/, "`", s) % 2)
		fail("an odd number of backticks (a template literal spanning lines)")
	end = kind == "js" ? "</script" : "</style"
	if (index(tolower(s), end))
		fail("\"" end "\" would end the element early")
	print s
}
# One line of markup.
function html(s,   low) {
	s = trim(s)
	if (s ~ /^<script src="[^"]+"><\/script>$/) {
		if (!bundle) {
			print "<script>"
			print "(function () {"
			print "\"use strict\";"
			bundle = 1
		}
		inline_file(path_of(s, "src"), "js")
		return
	}
	if (s == "" || (s ~ /^<!--[^#]/ && index(s, "-->") == length(s) - 2))
		return
	close_bundle()
	if (s ~ /^<link rel="stylesheet" href="[^"]+">$/) {
		print "<style>"
		inline_file(path_of(s, "href"), "css")
		print "</style>"
		return
	}
	if (s ~ /^<!--#include file="[^"]+" -->$/) {
		inline_file(path_of(s, "file"), "html")
		return
	}
	low = tolower(s)
	if (index(low, "<!--") && !index(low, "-->"))
		fail("an HTML comment must end on its line")
	if (low ~ /<(script|style|pre|textarea)([ >]|$)/ || low ~ /<link[^>]*stylesheet/)
		fail("inline script, style, pre or textarea, or a stylesheet link not in directive form")
	print s
}
{
	where = FILENAME ":" FNR
	html($0)
}
END {
	if (failed)
		exit 1
	close_bundle()
}
' "$1"
