#define _XOPEN_SOURCE 700
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ide/debug/config.h"
#include "platform/program.h"
#include "../test_support.h"

#include <assert.h>
#include <yyjson.h>

static char base[PATH_MAX];

static const char *put(const char *project, const char *name, const char *text)
{
    static char path[PATH_MAX];
    int n = snprintf(path, sizeof(path), "%s/%s/%s", base, project, name);
    assert(n > 0 && (size_t)n < sizeof(path));
    char *slash = strrchr(path, '/');
    *slash = '\0';
    test_mkdir_p(path);
    *slash = '/';
    test_write_string(path, text);
    return path;
}

static char *read_file(const char *path)
{
    static char text[4096];
    FILE *file = fopen(path, "rb");
    assert(file);
    text[fread(text, 1, sizeof(text) - 1, file)] = '\0';
    assert(!fclose(file));
    return text;
}

/* Compares the labels, sources, and arguments of all suggestions. Each line of expected is
 * "label|source|arguments". file is relative to the project, or NULL. */
static wsap_dap_config *check(const char *project, const char *file, uint32_t line, const char *expected)
{
    char root[PATH_MAX], path[2 * PATH_MAX];
    test_path_join(root, sizeof(root), base, project);
    struct wsap_debug_context context = {.root = root, .line = line - 1, .project = true};
    if (file) {
        snprintf(path, sizeof(path), "%s/%s", root, file);
        context.file = path;
        context.lang = wsap_lang_detect(path, NULL);
        context.text = read_file(path);
    }
    wsap_dap_config *configs;
    size_t count, used = 0;
    assert(wsap_debug_suggest(&context, &configs, &count));
    char actual[8192] = "";
    for (size_t i = 0; i < count; i++) {
        used += (size_t)snprintf(actual + used, sizeof(actual) - used, "%s|%s|", configs[i].label, configs[i].source);
        for (size_t j = 0; j < configs[i].arg_count; j++)
            used += (size_t)snprintf(actual + used, sizeof(actual) - used, "%s%s", j ? " " : "", configs[i].args[j]);
        used += (size_t)snprintf(actual + used, sizeof(actual) - used, "\n");
        assert(used < sizeof(actual));
    }
    if (strcmp(actual, expected)) fprintf(stderr, "%s, %s:\n%s\nexpected:\n%s\n", project, file, actual, expected);
    assert(!strcmp(actual, expected));
    /* The caller checks the first one in detail. */
    for (size_t i = 1; i < count; i++) wsap_dap_config_clear(&configs[i]);
    return configs;
}

static void done(wsap_dap_config *configs) { wsap_dap_configs_free(configs, configs ? 1 : 0); }

static bool ends(const char *text, const char *suffix)
{
    size_t length = strlen(text), end = strlen(suffix);
    return length >= end && !strcmp(text + length - end, suffix);
}

static void test_python(void)
{
    put("api", "pyproject.toml", "");
    put("api", "app/main.py", "import fastapi\n\napp: fastapi.FastAPI = fastapi.FastAPI(title='x')\n");
    put("api", "venv/pyvenv.cfg", "");
    put("api", "venv/lib/app.py", "app = FastAPI()\n");
    put("api", "node_modules/x/app.py", "app = FastAPI()\n");
    wsap_dap_config *first = check("api", "app/main.py", 1,
        "uvicorn app.main:app|FastAPI|app.main:app --reload\npython app/main.py|Python|\n");
    assert(!strcmp(first->adapter, "Debugpy") && !strcmp(first->options, "{\"module\":\"uvicorn\"}"));
    assert(!first->program && !first->build_count && ends(first->cwd, "/api"));
    done(first);

    /* A service in a subfolder runs there. src is on the import path but not in the name. */
    put("mono", "back/requirements.txt", "");
    put("mono", "back/src/shop/api.py", "# x = FastAPI()\nservice = FastAPI()\n");
    put("mono", "front/src/shop/__init__.py", "import flask\n\ndef create_app():\n    app = flask.Flask('a')\n");
    put("mono", "front/setup.py", "");
    put("mono", "site/__init__.py", "from flask import Flask\nweb = Flask(__name__)\n");
    first = check("mono", NULL, 1,
        "flask --app site:web run|Flask|--app site:web run --debug\n"
        "uvicorn shop.api:service|FastAPI|shop.api:service --reload --app-dir src\n"
        "flask --app src/shop/__init__.py run|Flask|--app src/shop/__init__.py run --debug\n");
    done(first);

    put("django", "web/manage.py", "import os\n");
    put("django", "web/shop/__init__.py", "");
    put("django", "web/shop/views.py", "x = 1\n");
    put("django", "web/tests/conftest.py", "");
    const char *tests =
        "class TestShop:\n"
        "    @pytest.mark.x\n"
        "    def test_view(\n"
        "        self,\n"
        "    ):\n"
        "        text = \"\"\"\n"
        "not code\n"
        "\"\"\"\n"
        "        assert text\n"
        "\n"
        "    def helper(self):\n"
        "        pass\n"
        "\n"
        "async def test_last():\n"
        "    def test_inner(): pass\n"
        "    assert True\n";
    put("django", "web/tests/test_shop.py", tests);
    first = check("django", "web/shop/views.py", 1,
        "web/manage.py runserver|Django|runserver\npython web/shop/views.py|Python|\n"
        "python -m shop.views|Python|\npytest web/|pytest|\n");
    assert(!strcmp(first->options, "{\"django\":true}") && ends(first->cwd, "/django/web"));
    assert(ends(first->program, "/django/web/manage.py"));
    done(first);
#define COMMON "pytest web/tests/test_shop.py|pytest|tests/test_shop.py\nweb/manage.py runserver|Django|runserver\n" \
               "pytest web/|pytest|\n"
    static const char method[] = "pytest web/tests/test_shop.py::TestShop::test_view|pytest|"
                                 "tests/test_shop.py::TestShop::test_view\n" COMMON;
    static const char last[] = "pytest web/tests/test_shop.py::test_last|pytest|tests/test_shop.py::test_last\n" COMMON;
    static const uint8_t in_method[] = {2, 3, 5, 7, 9};
    for (size_t i = 0; i < sizeof(in_method); i++) done(check("django", "web/tests/test_shop.py", in_method[i], method));
    done(check("django", "web/tests/test_shop.py", 1, COMMON));
    done(check("django", "web/tests/test_shop.py", 12, COMMON));
    for (uint32_t line = 14; line <= 16; line++) done(check("django", "web/tests/test_shop.py", line, last));
    done(check("django", "web/tests/test_shop.py", 0, last));
    put("django", "web/tests/test_short.py", "\n\n");
    done(check("django", "web/tests/test_short.py", 1,
        "pytest web/tests/test_short.py|pytest|tests/test_short.py\n"
        "web/manage.py runserver|Django|runserver\npytest web/|pytest|\n"));
}

static void test_compiled(void)
{
    put("rust", "Cargo.toml", "[workspace]\nmembers = [\"a\", \"b\"]\n");
    put("rust", "a/Cargo.toml", "[package]\nname = \"alpha\"\n[dependencies]\nname = \"no\"\n");
    put("rust", "a/src/main.rs", "fn main() {}\n");
    put("rust", "a/src/bin/tool.rs", "fn main() {}\n");
    put("rust", "a/src/bin/large/main.rs", "fn main() {}\n");
    put("rust", "a/src/bin/large/part.rs", "");
    put("rust", "b/Cargo.toml", "[package]\nname = 'beta'\n\n[[bin]]\nname = \"named\"\npath = \"src/main.rs\"\n");
    put("rust", "b/src/main.rs", "fn main() {}\n");
    put("rust", "c/Cargo.toml", "[package]\nname = \"library\"\n");
    unsetenv("CARGO_TARGET_DIR");
    wsap_dap_config *first = check("rust", "b/src/main.rs", 1,
        "cargo run --bin named|Cargo|\ncargo run --bin alpha|Cargo|\n"
        "cargo run --bin large|Cargo|\ncargo run --bin tool|Cargo|\n");
#ifdef _WIN32
    assert(ends(first->program, "/rust/target/debug/named.exe"));
#else
    assert(ends(first->program, "/rust/target/debug/named"));
#endif
    assert(ends(first->cwd, "/rust/b") && first->build_count == 4 && !first->build_is_task);
    assert(!strcmp(first->build[0], "cargo") && !strcmp(first->build[3], "named"));
    done(first);

    put("go", "go.mod", "module x\n");
    put("go", "main.go", "// x\npackage main\n");
    put("go", "cmd/tool/main.go", "package main\n");
    put("go", "lib/main.go", "package lib\n");
    put("go", "lib/lib_test.go", "package lib\n\nfunc TestOne(t *testing.T) {\n\tt.Run()\n}\n\nfunc helper() {\n}\n");
    first = check("go", "lib/lib_test.go", 4,
        "go test ./lib -run TestOne|Go|-test.run ^TestOne$\ngo test ./lib|Go|\ngo run .|Go|\ngo run ./cmd/tool|Go|\n");
    assert(!strcmp(first->options, "{\"mode\":\"test\"}") && ends(first->program, "/go/lib"));
    done(first);
    done(check("go", "lib/lib_test.go", 6, "go test ./lib|Go|\ngo run .|Go|\ngo run ./cmd/tool|Go|\n"));
    done(check("go", "lib/lib_test.go", 0, "go test ./lib|Go|\ngo run .|Go|\ngo run ./cmd/tool|Go|\n"));
    first = check("go", "cmd/tool/main.go", 1, "go run ./cmd/tool|Go|\ngo run .|Go|\n");
    assert(ends(first->cwd, "/go") && !first->build_count);
    done(first);

    char targets[5 * PATH_MAX];
    put("meson", "src/app.c", "");
    snprintf(targets, sizeof(targets),
        "[{\"name\":\"other\",\"type\":\"executable\",\"filename\":[\"%s/meson/out/other\"],\"installed\":false},"
        "{\"name\":\"lib\",\"type\":\"static library\",\"filename\":[\"x\"]},"
        "{\"name\":\"dep\",\"type\":\"executable\",\"filename\":[\"y\"],\"subproject\":\"z\"},"
        "{\"name\":\"tool\",\"type\":\"executable\",\"filename\":[\"%s/meson/out/tool\"],\"installed\":true},"
        "{\"name\":\"app\",\"type\":\"executable\",\"filename\":[\"%s/meson/out/app\"],"
        "\"target_sources\":[{\"linker\":[]},{\"sources\":[\"%s/meson/src/app.c\"]}]}]", base, base, base, base);
    put("meson", "out/meson-info/intro-targets.json", targets);
    first = check("meson", "src/app.c", 1, "out/app|Meson|\nout/tool|Meson|\nout/other|Meson|\n");
    assert(!strcmp(first->adapter, "CodeLLDB") && first->build_count == 5 && !strcmp(first->build[4], "app:executable"));
    assert(ends(first->build[3], "/meson/out"));
    done(first);
    /* A folder with debug symbols comes before a folder without them. */
    static const char *const kinds[] = {"fast", "slow"};
    for (size_t i = 0; i < 2; i++) {
        char name[64];
        snprintf(name, sizeof(name), "%s/meson-info/intro-targets.json", kinds[i]);
        snprintf(targets, sizeof(targets), "[{\"name\":\"p\",\"type\":\"executable\","
                 "\"filename\":[\"%s/symbols/%s/p\"]}]", base, kinds[i]);
        put("symbols", name, targets);
        snprintf(name, sizeof(name), "%s/meson-info/intro-buildoptions.json", kinds[i]);
        put("symbols", name, i ? "[{\"name\":\"debug\",\"value\":true}]"
                               : "[{\"name\":\"x:debug\",\"value\":true},{\"name\":\"debug\",\"value\":false}]");
    }
    done(check("symbols", NULL, 1, "slow/p|Meson|\nfast/p|Meson|\n"));
    /* Malformed Meson metadata (objects instead of arrays) must not trigger UB. */
    put("bad_meson", "build/meson-info/intro-targets.json", "{\"not\":\"array\"}");
    put("bad_meson", "build/meson-info/intro-buildoptions.json", "{\"not\":\"array\"}");
    done(check("bad_meson", NULL, 1, ""));
    snprintf(targets, sizeof(targets),
        "[{\"name\":\"p\",\"type\":\"executable\",\"filename\":[\"%s/bad_src/build/p\"],"
        "\"target_sources\":{\"bad\":1}},{\"name\":\"q\",\"type\":\"executable\","
        "\"filename\":[\"%s/bad_src/build/q\"],\"target_sources\":[{\"sources\":123}]}]", base, base);
    put("bad_src", "build/meson-info/intro-targets.json", targets);
    put("bad_src", "src/a.c", "");
    done(check("bad_src", "src/a.c", 1, "build/p|Meson|\nbuild/q|Meson|\n"));
#ifndef _WIN32
    /* Only files with the header of a native program qualify. */
    const char *program = put("make", "app", "\177ELF............");
    put("make", "Makefile", "app:\n");
    assert(!chmod(program, 0755));
    chmod(put("make", "Makefile", ""), 0644);
    chmod(put("make", "script", "#!/bin/sh\nexit 0\n"), 0755);
    chmod(put("make", "lib.so.1", "\177ELF............"), 0755);
    chmod(put("make", "bin/tool", "\177ELF............"), 0755);
    char app[PATH_MAX + 16];
    snprintf(app, sizeof(app), "%s/make/app", base);
    assert(!chmod(app, 0755));
    done(check("make", NULL, 1, "app|Make|\nbin/tool|Make|\n"));
    put("cmake", "build/CMakeCache.txt", "");
    put("cmake", "build/Makefile", "");
    chmod(put("cmake", "build/CMakeFiles/probe", "\177ELF............"), 0755);
    chmod(put("cmake", "build/src/app", "\177ELF............"), 0755);
    done(check("cmake", NULL, 1, "build/src/app|CMake|\n"));
#endif
    done(check("none", put("none", "notes.txt", "") ? "notes.txt" : NULL, 1, ""));
}

/* The adapter names of Zed become programs. Other adapters stay as they are. */
/* Checks the options of the first suggestion and releases it. */
static void check_options(wsap_dap_config *config, const char *cwd, const char *program, const char *options)
{
    assert(!strcmp(config->adapter, "JavaScript") && ends(config->cwd, cwd) && ends(config->program, program));
    if (strcmp(config->options, options)) fprintf(stderr, "%s\nexpected:\n%s\n", config->options, options);
    assert(!strcmp(config->options, options));
    done(config);
}

static void test_javascript(void)
{
    static const char node[] = "{\"type\":\"pwa-node\"}";
    put("web", "package.json",
        "{\"packageManager\": \"pnpm@10.1.0\", \"workspaces\": [\"packages/*\"],"
        " \"scripts\": {\"build\": \"node build.js\", \"test\": \"vitest run\", \"dev\": \"vite --port 5199\","
        " \"predev\": \"node setup.js\", \"lint\": \"eslint .\", \"prepare\": \"husky\"},"
        " \"devDependencies\": {\"vite\": \"8\"}}");
    put("web", "node_modules/vitest/vitest.mjs", "");
    put("web", "node_modules/left-pad/package.json", "{\"scripts\": {\"dev\": \"node .\"}}");
    put("web", "src/math.test.ts",
        "import { it } from 'vitest';\n"
        "const quote = /it\\('no'\\)|[\"'`/]/;\n"
        "// it('comment', () => {\n"
        "describe('math (basic)', () => {\n"
        "  it('adds \"small\" numbers', () => {\n"
        "    expect(')').toBe(1);\n"
        "  });\n"
        "\n"
        "  it.each([[1, ')'], [2, 3]])('adds %i and $b.name', (a, b) => {\n"
        "    check(a, b);\n"
        "  });\n"
        "  it(`is ${quote.flags}\\``, async () => {\n"
        "    run();\n"
        "  });\n"
        "});\n"
        "it.only('is unfinished', () => {\n"
        "  run(\n");
#define SCRIPTS "pnpm run dev|pnpm|run dev\npnpm run test|pnpm|run test\npnpm run build|pnpm|run build\n" \
                "Chrome on localhost:5199|Chrome|\nnpm run start (packages/api)|npm|run start\n"
#define VITEST "|Vitest|run --testTimeout=0 --hookTimeout=0 src/math.test.ts"
    put("web", "packages/api/package.json",
        "{\"packageManager\": \"npm@11\", \"type\": \"module\", \"scripts\": {\"start\": \"node main.ts\"}}");
    static const struct { uint32_t line; const char *name, *pattern; } tests[] = {
        {5, "math (basic) adds \"small\" numbers", "^ ?math \\(basic\\)( > | )adds \"small\" numbers$"},
        {6, "math (basic) adds \"small\" numbers", "^ ?math \\(basic\\)( > | )adds \"small\" numbers$"},
        {8, "math (basic)", "^ ?math \\(basic\\)( |$)"},
        {10, "math (basic) adds … and …", "^ ?math \\(basic\\)( > | )adds .* and .*$"},
        {13, "math (basic) is …`", "^ ?math \\(basic\\)( > | )is .*`$"},
        {17, "is unfinished", "^ ?is unfinished$"},
    };
    char expected[2048];
    for (size_t i = 0; i < sizeof(tests) / sizeof(*tests); i++) {
        snprintf(expected, sizeof(expected), "vitest src/math.test.ts: %s" VITEST " -t %s\nvitest src/math.test.ts" VITEST
                 "\n" SCRIPTS, tests[i].name, tests[i].pattern);
        check_options(check("web", "src/math.test.ts", tests[i].line, expected), "/web",
                      "/web/node_modules/vitest/vitest.mjs", node);
    }
    done(check("web", "src/math.test.ts", 2, "vitest src/math.test.ts" VITEST "\n" SCRIPTS));

    /* The file itself runs with the first loader that the package has. */
    put("web", "packages/api/main.ts", "start();\n");
#define API(label) label "|Node.js|\nnpm run start (packages/api)|npm|run start\npnpm run dev|pnpm|run dev\n" \
                   "pnpm run test|pnpm|run test\npnpm run build|pnpm|run build\nChrome on localhost:5199|Chrome|\n"
    check_options(check("web", "packages/api/main.ts", 1, API("node packages/api/main.ts")), "/web/packages/api",
                  "/packages/api/main.ts", node);
    put("web", "node_modules/ts-node/package.json", "{}");
    check_options(check("web", "packages/api/main.ts", 1, API("ts-node packages/api/main.ts")), "/web/packages/api",
                  "/main.ts", "{\"type\":\"pwa-node\",\"runtimeArgs\":[\"--loader\",\"ts-node/esm\"]}");
    put("web", "node_modules/tsx/package.json", "{}");
    check_options(check("web", "packages/api/main.ts", 1, API("tsx packages/api/main.ts")), "/web/packages/api",
                  "/main.ts", "{\"type\":\"pwa-node\",\"runtimeArgs\":[\"--import\",\"tsx\"]}");
    put("web", "packages/api/main.ts", "import test from \"node:test\";\ntest('a.b', () => {\n});\n");
    check_options(check("web", "packages/api/main.ts", 2, "node --test packages/api/main.ts: a.b|Node.js|\n"
                        API("node --test packages/api/main.ts")), "/web/packages/api", "/main.ts",
                  "{\"type\":\"pwa-node\",\"runtimeArgs\":[\"--import\",\"tsx\",\"--test-name-pattern=^a\\\\.b$\"]}");

    /* The other runners. */
    static const struct { const char *module, *import, *line; } runners[] = {
        {"jest/bin/jest.js", "", "jest a.test.js: list has \"one\"|Jest|--runInBand --testTimeout=86400000 "
         "--runTestsByPath a.test.js -t ^list has \"one\"$\njest a.test.js|Jest|--runInBand --testTimeout=86400000 "
         "--runTestsByPath a.test.js\n"},
        {"mocha/bin/mocha.js", "import 'mocha';\n", "mocha a.test.js: list has \"one\"|Mocha|--timeout=0 a.test.js --grep "
         "^list has \"one\"$\nmocha a.test.js|Mocha|--timeout=0 a.test.js\n"},
        {"@playwright/test/cli.js", "import '@playwright/test';\n", "playwright test a.test.js: list has \"one\"|Playwright|"
         "test --workers=1 --timeout=0 a.test.js:3\nplaywright test a.test.js|Playwright|"
         "test --workers=1 --timeout=0 a.test.js\n"},
    };
    put("runners", "package.json", "{}");
    for (size_t i = 0; i < 3; i++) {
        char name[PATH_MAX], text[512];
        snprintf(name, sizeof(name), "node_modules/%s", runners[i].module);
        put("runners", name, "");
        snprintf(text, sizeof(text), "%s%stest.describe('list', () => {\n  test('has \\\"one\\\"', () => {\n  });\n});\n",
                 runners[i].import, *runners[i].import ? "" : "\n");
        put("runners", "a.test.js", text);
        done(check("runners", "a.test.js", 3, runners[i].line));
    }

    put("deno", "deno.json", "{}");
    put("deno", "main.ts", "console.log(1);\n");
    check_options(check("deno", "main.ts", 1, "deno run main.ts|Deno|\n"), "/deno", "/main.ts",
                  "{\"type\":\"pwa-node\",\"runtimeExecutable\":\"deno\",\"runtimeArgs\":[\"run\",\"--allow-all\"]}");
    put("deno", "types.d.ts", "declare const a: number;\n");
    done(check("deno", "types.d.ts", 1, ""));
    /* Overflowing --port and unclosed test name string literal are ignored safely. */
    put("badjs", "package.json",
        "{\"scripts\":{\"dev\":\"vite --port 999999999999999999999999999\"},\"devDependencies\":{\"vite\":\"8\"}}");
    put("badjs", "a.test.js", "import 'vitest';\nit('unclosed\n");
    put("badjs", "node_modules/vitest/vitest.mjs", "");
    done(check("badjs", "a.test.js", 2,
        "vitest a.test.js|Vitest|run --testTimeout=0 --hookTimeout=0 a.test.js\n"
        "npm run dev|npm|run dev\nChrome on localhost:5173|Chrome|\n"));
}

static void test_resolve(void)
{
    char *args[] = {"--dap"};
    wsap_dap_config config = {.adapter = "/usr/bin/other"}, copy;
    assert(wsap_dap_config_copy(&copy, &config) && wsap_debug_resolve(&copy, "python"));
    assert(!strcmp(copy.adapter, "/usr/bin/other") && !copy.adapter_arg_count && copy.kind == WSAP_DAP_PLAIN);
    wsap_dap_config_clear(&copy);
    config = (wsap_dap_config){.adapter = "gdb", .adapter_args = args, .adapter_arg_count = 1};
    assert(wsap_dap_config_copy(&copy, &config) && wsap_debug_resolve(&copy, NULL));
    assert(!strcmp(copy.adapter, "gdb") && copy.adapter_arg_count == 1);
    wsap_dap_config_clear(&copy);
    config = (wsap_dap_config){.adapter = "Debugpy"};
    assert(wsap_dap_config_copy(&copy, &config) && wsap_debug_resolve(&copy, "/venv/bin/python"));
    assert(copy.kind == WSAP_DAP_DEBUGPY && !strcmp(copy.adapter, "/venv/bin/python") && !strcmp(copy.adapter_args[2], "debugpy.adapter"));
    wsap_dap_config_clear(&copy);
    config = (wsap_dap_config){.adapter = "Delve"};
    assert(wsap_dap_config_copy(&copy, &config) && wsap_debug_resolve(&copy, NULL));
    assert(copy.kind == WSAP_DAP_DELVE && copy.adapter_arg_count == 2 && strstr(copy.adapter, "dlv"));
    wsap_dap_config_clear(&copy);
#ifndef _WIN32
    /* The editor downloads js-debug before the first launch. */
    char folder[PATH_MAX], *path = strdup(getenv("PATH"));
    const char *node = put("tools", "node", "#!/bin/sh\n");
    assert(path && !chmod(node, 0755));
    test_path_join(folder, sizeof(folder), base, "tools");
    assert(!setenv("PATH", folder, 1));
    test_path_join(folder, sizeof(folder), base, "data");
    assert(!setenv("XDG_DATA_HOME", folder, 1));
    config = (wsap_dap_config){.adapter = "JavaScript"};
    assert(wsap_dap_config_copy(&copy, &config) && wsap_debug_resolve(&copy, NULL));
    assert(!strcmp(copy.adapter, "JavaScript") && !copy.adapter_arg_count);
    put("data", "wsap_editor/debug_adapters/js-debug-1.151.0/src/dapDebugServer.js", "");
    assert(wsap_debug_resolve(&copy, NULL));
    assert(copy.kind == WSAP_DAP_JS && copy.adapter_arg_count == 4 && ends(copy.adapter, "/tools/node"));
    assert(ends(copy.adapter_args[1], "/dapDebugServer.js") && !strcmp(copy.adapter_args[3], "127.0.0.1"));
    wsap_dap_config_clear(&copy);
    assert(!setenv("PATH", path, 1));
    free(path);
#endif
    config = (wsap_dap_config){.adapter = "CodeLLDB"};
    assert(wsap_dap_config_copy(&copy, &config) && wsap_debug_resolve(&copy, NULL));
    assert(strcmp(copy.adapter, "CodeLLDB") && copy.kind == WSAP_DAP_PLAIN);
    wsap_dap_config_clear(&copy);
}

static void add_entry(const char *before, const char *after)
{
    size_t offset;
    char *entry = wsap_debug_list_entry(before, "{\n    \"a\": 1\n}", &offset);
    assert(!entry == !after);
    if (!entry) return;
    char text[512];
    snprintf(text, sizeof(text), "%.*s%s%s", (int)offset, before, entry, before + offset);
    if (strcmp(text, after)) fprintf(stderr, "%s\nexpected:\n%s\n", text, after);
    assert(!strcmp(text, after));
    yyjson_doc *doc = yyjson_read_opts(text, strlen(text), YYJSON_READ_ALLOW_COMMENTS | YYJSON_READ_ALLOW_TRAILING_COMMAS,
                                       NULL, NULL);
    assert(doc);
    yyjson_doc_free(doc);
    free(entry);
}

static void test_json(void)
{
#define ENTRY "\n    {\n        \"a\": 1\n    }"
    add_entry("[]\n", "[" ENTRY "\n]\n");
    add_entry("// [ x\n[\n    {\"b\": \"]\\\"\"} // ]\n]\n", "// [ x\n[\n    {\"b\": \"]\\\"\"}," ENTRY " // ]\n]\n");
    add_entry("[{\"b\": [1]}, /* ] */\n]", "[{\"b\": [1]}," ENTRY " /* ] */\n]");
    add_entry("{\"configurations\": [\n]}", "{\"configurations\": [\n        {\n            \"a\": 1\n        }\n]}");
    add_entry("[{\"b\": 1}", NULL);
    add_entry("{}", NULL);
    add_entry("[\"", NULL);

    /* An entry survives the way through debug.json, including variables and unknown keys. */
    char root[PATH_MAX], file[2 * PATH_MAX], error[128];
    test_path_join(root, sizeof(root), base, "saved \"x\"");
#ifdef _WIN32
    test_path_join(root, sizeof(root), base, "saved x");
#endif
    snprintf(file, sizeof(file), "%s/src/a.b.py", root);
    char *args[] = {"--reload", "a b"}, *build[] = {"cargo", "build"};
    char program[2 * PATH_MAX], cwd[2 * PATH_MAX];
    snprintf(program, sizeof(program), "%s/run.py", root);
    snprintf(cwd, sizeof(cwd), "%s/src", root);
    wsap_dap_env env[] = {{"MODE", "dev"}, {"UNSET", NULL}};
    wsap_dap_config config = {
        .label = "Server", .adapter = "Debugpy", .program = program, .cwd = cwd, .args = args, .arg_count = 2,
        .env = env, .env_count = 2, .build = build, .build_count = 2, .options = "{\"django\":true,\"port\":{\"a\":[1]}}",
    };
    char *json = wsap_dap_config_json(&config, root);
    assert(json && strstr(json, "\"$ZED_WORKTREE_ROOT/run.py\"") && !strstr(json, base));
    size_t offset, count;
    char *entry = wsap_debug_list_entry("[]", json, &offset), text[4096];
    snprintf(text, sizeof(text), "[%s,\n{\"label\": \"${ZED_STEM} $ZED_FILENAME $ZED_RELATIVE_DIR ${ZED_COLUMN:7} $ZED_NONE $HOME\", "
             "\"adapter\": \"GDB\", \"request\": \"attach\", \"processId\": 12, \"build\": \"Compile\"}\n]", entry);
    char dir[2 * PATH_MAX];
    snprintf(dir, sizeof(dir), "%s/.zed", root);
    test_mkdir_p(dir);
    snprintf(dir, sizeof(dir), "%s/.zed/debug.json", root);
    test_write_string(dir, text);
    wsap_dap_config *configs;
    if (!wsap_dap_load_configs(root, file, &configs, &count, error, sizeof(error))) {
        fprintf(stderr, "%s\n%s\n", error, text);
        assert(false);
    }
    assert(count == 2 && !strcmp(configs[0].program, program) && !strcmp(configs[0].cwd, cwd));
    assert(!strcmp(configs[0].options, config.options) && configs[0].arg_count == 2 && configs[0].env_count == 2);
    assert(configs[0].build_count == 2 && !strcmp(configs[0].build[1], "build") && !configs[0].build_is_task);
    assert(!strcmp(configs[0].source, ".zed/debug.json"));
    assert(!strcmp(configs[1].label, "a.b a.b.py src 7 $ZED_NONE $HOME"));
    assert(configs[1].attach_pid == 12 && configs[1].build_is_task && !strcmp(configs[1].build[0], "Compile"));
    assert(!configs[1].options && !strcmp(configs[1].cwd, root));
    wsap_dap_configs_free(configs, count);
    free(entry);
    free(json);
}

int main(void)
{
    test_temp_dir_create(base, sizeof(base), "debug-config");
    test_python();
    test_compiled();
    test_javascript();
    test_resolve();
    test_json();
    test_temp_dir_remove(base);
    return 0;
}
