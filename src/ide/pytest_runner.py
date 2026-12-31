"""Report one file's pytest outcomes to the editor over a private output stream."""

import ast
import json
import os
import sys
import tokenize

# Keep pytest's capture and user output separate from protocol messages.
_events = os.fdopen(os.dup(1), "w", encoding="utf-8", newline="\n", buffering=1)
with open(os.devnull, "w") as _sink:
    os.dup2(_sink.fileno(), 1)
    os.dup2(_sink.fileno(), 2)


def _send(**fields):
    if "message" in fields:
        fields["message"] = fields["message"].replace("\0", "\\0")
    _events.write(json.dumps(fields, separators=(",", ":")) + "\n")


def _enclosing(path, line):
    """Return definition ranges, including decorators, that enclose the caret."""
    try:
        with tokenize.open(path) as source:
            tree = ast.parse(source.read(), filename=path)
    except (SyntaxError, UnicodeError):
        # Let pytest report the collection error and the original location.
        return []
    result = []
    for node in ast.walk(tree):
        if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)):
            start = min((d.lineno for d in node.decorator_list), default=node.lineno)
            if start <= line <= node.end_lineno:
                result.append((start, node.lineno))
    return result


def _reason(report):
    if report.skipped:
        reason = getattr(report, "wasxfail", "") or report.longrepr
        return str(reason[-1] if isinstance(reason, tuple) else reason)[-2048:]
    if not report.failed:
        return ""
    sections = [report.longreprtext[-8192:]]
    for title, body in report.sections:
        if body:
            sections.append((title + "\n" + body[-2048:])[-2304:])
    return "\n".join(sections)[:12288].strip()


def _line(report):
    location = getattr(report, "location", None)
    return location[1] + 1 if location and location[1] is not None else 1


class _Reporter:
    def __init__(self, path, line, failures):
        self.path = path
        self.line = line
        self.failures = failures
        self.pending = {}
        self.message = ""
        self.errors = 0

    def pytest_collection_modifyitems(self, config, items):
        if not self.line:
            return
        spans = _enclosing(self.path, self.line) if self.line > 0 else []
        selected, excluded = [], []
        for item in items:
            if self.line < 0:
                match = item.nodeid in self.failures
            else:
                match = any(lo <= _line(item) <= hi for lo, hi in spans)
            (selected if match else excluded).append(item)
        if self.line < 0 and len(selected) != len(self.failures):
            self.message = "Some failed test IDs no longer exist. Run the file again."
        if excluded:
            config.hook.pytest_deselected(items=excluded)
            items[:] = selected

    def pytest_collection_finish(self, session):
        _send(event="collected", count=len(session.items))

    def pytest_collectreport(self, report):
        if report.failed:
            self.errors += 1
            message, lineno = _reason(report), 1
            try:
                with tokenize.open(self.path) as source:
                    ast.parse(source.read(), filename=self.path)
            except SyntaxError as exc:
                lineno = exc.lineno or 1
                message = f"{os.path.basename(self.path)}:{lineno}  {exc.msg}"
            except (OSError, UnicodeError):
                pass
            _send(event="collection", id=report.nodeid or os.path.basename(self.path),
                  line=lineno, status="failed", message=message, ms=0)

    def pytest_runtest_logreport(self, report):
        case = self.pending.setdefault(report.nodeid, {
            "id": report.nodeid, "line": _line(report), "status": "passed",
            "message": "", "ms": 0.0,
        })
        case["ms"] += report.duration * 1000
        if report.failed:
            crash = getattr(report.longrepr, "reprcrash", None)
            path = getattr(crash, "path", None)
            if path and os.path.normcase(os.path.abspath(path)) == os.path.normcase(os.path.abspath(self.path)):
                case["line"] = max(1, crash.lineno)
        if report.failed or (report.skipped and case["status"] != "failed"):
            case["status"] = "failed" if report.failed else "skipped"
            case["message"] = _reason(report)
        if report.when == "teardown":
            self.pending.pop(report.nodeid)
            _send(event="test", **case)

    def pytest_internalerror(self, excrepr):
        self.message = str(excrepr)[-2048:]


def _run():
    try:
        import pytest
    except ImportError as exc:
        _send(event="error", message=f"Install pytest in the selected interpreter. {exc}")
        return 4
    path = sys.argv[1]
    line = int(sys.argv[2])
    failures = set(json.load(sys.stdin.buffer)) if line < 0 else set()
    reporter = _Reporter(path, line, failures)
    result = int(pytest.main([path, "--color=no", "--tb=short"], plugins=[reporter]))
    message = reporter.message
    if not message and result == 5:
        message = "No test at the cursor" if line > 0 else "No tests collected"
    if not message and result > 1 and not reporter.errors:
        message = f"pytest exited with code {result}. Check the project's pytest configuration."
    _send(event="finished", message=message)
    return result


try:
    sys.exit(_run())
except Exception as exc:
    _send(event="error", message=f"{type(exc).__name__}  {exc}"[:2048])
    sys.exit(3)
