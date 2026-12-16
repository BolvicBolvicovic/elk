# Error index

Every message `elk --check FILE` can print for a config problem, with the entry that explains it. `--check` reports the first problem and exits.

A message about a form starts with where that form is: `FILE:LINE: ` when the config was read from a file, `line LINE: ` when it came from text in memory (the playground, `elk_load_config()` with `ELK_CONFIG_TEXT`). The line is that of the innermost form the message is about: the option for `(port 99999)`, the point for a mistake in its behaviour, the second of two clashing devices. A syntax error names the line where the unclosed form starts, or where the stray `)` is. The rows below show the message without this prefix. A problem that is about no single form (the file cannot be read, it has no `(device ...)`) has no line.

```text
plc.scm:7: (port 99999): must be between 1 and 65535
plc.scm:12: holding: unknown option 'statik'. Allowed: type, word-order, ...
plc.scm:20: syntax error: missing close paren
```

The tables below are generated from the Errors section of each reference entry, so a message is documented in one place only: the entry. Each row links to that section.
