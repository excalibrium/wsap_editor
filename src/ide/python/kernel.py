"""Execute notebook cells and interactive selections in a persistent namespace."""

import ast
import contextlib
import io
import json
import sys
import textwrap
import traceback

_reader = sys.stdin
_writer = sys.stdout
_prefix = sys.argv.pop(1)
_namespace = {"__name__": "__main__"}
_executing = False

if sys.platform == "win32":
    import _thread
    import ctypes
    import threading

    _event = ctypes.c_void_p(int(sys.argv.pop()))

    def _interrupt():
        """Relay an interrupt from the editor to the executing main thread."""
        wait = ctypes.windll.kernel32.WaitForSingleObject
        while wait(_event, -1) == 0:
            if _executing:
                _thread.interrupt_main()

    threading.Thread(target=_interrupt, daemon=True).start()


def _report(**values):
    message = json.dumps({"id": _request["id"], **values})
    _writer.write(_prefix + message + "\n")
    _writer.flush()


class _ConsoleInput(io.TextIOBase):
    def readline(self, size=-1):
        """Request one line without consuming the next command as user input."""
        _report(input=True)
        reply = json.loads(_reader.readline())
        if reply is None:
            raise KeyboardInterrupt
        line = reply + "\n"
        return line if size < 0 else line[:size]


def _selection(source, path, first):
    # Before Python 3.14, dedent treats a blank CRLF line as unindented text.
    if "\r" in source:
        source = source.replace("\r\n", "\n").replace("\r", "\n")
    source = textwrap.dedent(source)
    if path != "<console>":
        _namespace["__file__"] = path
    try:
        tree = ast.parse(source, path)
    except SyntaxError as error:
        if error.lineno:
            error.lineno += first - 1
        if getattr(error, "end_lineno", None):
            error.end_lineno += first - 1
        raise
    if first > 1:
        ast.increment_lineno(tree, first - 1)
    # Interactive compilation uses sys.displayhook for bare expressions.
    return compile(ast.Interactive(tree.body), path, "single")


def _execute(request):
    global _executing
    source = request["code"]
    path = request.get("path")
    captured = io.StringIO() if path is None else None
    output = captured if captured is not None else _writer
    sys.stdin = io.StringIO() if path is None else _ConsoleInput()
    status = 0
    try:
        _executing = True
        with contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
            program = (compile(source, "<cell>", "exec") if path is None
                       else _selection(source, path, request["first"]))
            exec(program, _namespace)
    except SystemExit as error:
        if isinstance(error.code, int):
            status = error.code
        elif error.code is not None:
            print(error.code, file=output)
            status = 1
    except BaseException as error:
        status = 130 if isinstance(error, KeyboardInterrupt) else 1
        tb = error.__traceback__
        while tb and tb.tb_frame.f_globals is globals():
            tb = tb.tb_next
        if isinstance(error, SyntaxError):
            tb = None
        traceback.print_exception(type(error), error, tb, file=output)
    finally:
        _executing = False
        sys.stdin = _reader
    _report(rc=status, output=captured.getvalue() if captured is not None else "")


while True:
    try:
        _line = _reader.readline()
        if not _line:
            break
        _request = json.loads(_line)
        _execute(_request)
    except KeyboardInterrupt:
        continue
