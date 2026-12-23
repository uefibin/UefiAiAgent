#ifndef AGENT_HOST_UNIT_TEST
#define AGENT_HOST_UNIT_TEST
#endif
#include "AgentJson.h"

#ifdef AGENT_NO_LIBC
static unsigned char mArena[4 * 1024 * 1024];
static size_t mArenaUsed = 0;

void *host_calloc(size_t n, size_t sz) {
    size_t total = (n * sz + 15) & ~(size_t)15;
    if (mArenaUsed + total > sizeof(mArena)) {
        return (void *)0;
    }
    void *p = &mArena[mArenaUsed];
    for (size_t i = 0; i < total; i++) {
        mArena[mArenaUsed + i] = 0;
    }
    mArenaUsed += total;
    return p;
}

void host_free(void *p) { (void)p; }

void *host_memcpy(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    for (size_t i = 0; i < n; i++) d[i] = s[i];
    return dst;
}

void *memset(void *dst, int c, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    for (size_t i = 0; i < n; i++) d[i] = (unsigned char)c;
    return dst;
}

size_t host_strlen(const char *s) {
    size_t len = 0;
    while (s[len] != '\0') len++;
    return len;
}

int host_strcmp(const char *a, const char *b) {
    while (*a && (*a == *b)) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

static int host_strstr_check(const char *hay, const char *needle) {
    size_t nl = host_strlen(needle);
    if (nl == 0) return 1;
    while (*hay) {
        size_t i = 0;
        while (i < nl && hay[i] == needle[i]) i++;
        if (i == nl) return 1;
        hay++;
    }
    return 0;
}

#define CHECK(cond, code) do { if (!(cond)) return (code); } while (0)
#else
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define host_strlen strlen
#define host_strcmp strcmp
static int host_strstr_check(const char *hay, const char *needle) { return strstr(hay, needle) != NULL; }
#define CHECK(cond, code) assert(cond)
#endif

__declspec(dllexport) int run_json_tests(void) {
    const char *sample =
        "{"
        "  \"id\": \"chatcmpl-123\","
        "  \"choices\": [{"
        "    \"index\": 0,"
        "    \"message\": {"
        "      \"role\": \"assistant\","
        "      \"content\": \"Hello\\n\\\"UEFI\\\" \\u4E2D\\u6587\","
        "      \"tool_calls\": [{"
        "        \"id\": \"call_abc\","
        "        \"type\": \"function\","
        "        \"function\": {"
        "          \"name\": \"pci_scan\","
        "          \"arguments\": \"{\\\"verbose\\\":true}\""
        "        }"
        "      }]"
        "    }"
        "  }],"
        "  \"usage\": {\"total_tokens\": 42}"
        "}";

    JSON_VALUE *root = (JSON_VALUE *)0;
    EFI_STATUS st = JsonParse(sample, host_strlen(sample), &root);
    CHECK(st == EFI_SUCCESS && root != (JSON_VALUE *)0, 1);

    const JSON_VALUE *choices = JsonGetObjectField(root, "choices");
    CHECK(JsonArrayLen(choices) == 1, 2);
    const JSON_VALUE *msg = JsonGetObjectField(JsonArrayGet(choices, 0), "message");
    CHECK(msg != (const JSON_VALUE *)0, 3);

    const char *content = JsonGetString(JsonGetObjectField(msg, "content"));
    CHECK(content != (const char *)0, 4);
    CHECK(host_strstr_check(content, "\"UEFI\""), 5);
    CHECK(host_strstr_check(content, "\n"), 6);

    const JSON_VALUE *tcs = JsonGetObjectField(msg, "tool_calls");
    CHECK(JsonArrayLen(tcs) == 1, 7);
    const JSON_VALUE *fn = JsonGetObjectField(JsonArrayGet(tcs, 0), "function");
    CHECK(host_strcmp(JsonGetString(JsonGetObjectField(fn, "name")), "pci_scan") == 0, 8);

    INT64 tokens = 0;
    CHECK(JsonGetInt(JsonGetObjectField(JsonGetObjectField(root, "usage"), "total_tokens"), &tokens), 9);
    CHECK(tokens == 42, 10);

    AGENT_STRBUF ser = {0};
    CHECK(JsonSerialize(root, &ser) == EFI_SUCCESS, 11);
    CHECK(ser.Length > 0 && host_strstr_check(ser.Data, "pci_scan"), 12);
    AgentStrBufFree(&ser);
    JsonFree(root);

    // Negative cases: trailing garbage and malformed JSON
    const char *bad1 = "{\"a\":1} trailing";
    CHECK(JsonParse(bad1, host_strlen(bad1), &root) != EFI_SUCCESS, 13);
    const char *bad2 = "{\"a\":[1,2";
    CHECK(JsonParse(bad2, host_strlen(bad2), &root) != EFI_SUCCESS, 14);

    // Depth guard test (> 32 nested arrays)
    char deep[128];
    for (int i = 0; i < 45; i++) deep[i] = '[';
    for (int i = 45; i < 90; i++) deep[i] = ']';
    deep[90] = '\0';
    CHECK(JsonParse(deep, host_strlen(deep), &root) != EFI_SUCCESS, 15);

    // UTF-8 validation & sanitization in JsonEscapeAppend
    AGENT_STRBUF ubuf = {0};
    const char *valid_utf8 = "\xE4\xB8\xAD\xE6\x96\x87\xF0\x9F\x98\x80\xC3\xA9"; // 中文😀é
    CHECK(JsonEscapeAppend(&ubuf, valid_utf8) == EFI_SUCCESS, 16);
    CHECK(host_strcmp(ubuf.Data, "\"\xE4\xB8\xAD\xE6\x96\x87\xF0\x9F\x98\x80\xC3\xA9\"") == 0, 17);
    JSON_VALUE *reparsed = (JSON_VALUE *)0;
    CHECK(JsonParse(ubuf.Data, ubuf.Length, &reparsed) == EFI_SUCCESS && reparsed != (JSON_VALUE *)0, 18);
    JsonFree(reparsed);
    AgentStrBufFree(&ubuf);

    const char *bad_utf8_cases[] = {
        "A\xE4\xB8",
        "B\x80" "C",
        "D\xC0\xAF",
        "E\xED\xA0\x80" "F"
    };
    const char *bad_utf8_expected[] = {
        "\"A??\"",
        "\"B?C\"",
        "\"D??\"",
        "\"E???F\""
    };
    for (int i = 0; i < 4; i++) {
        AGENT_STRBUF bbuf = {0};
        CHECK(JsonEscapeAppend(&bbuf, bad_utf8_cases[i]) == EFI_SUCCESS, 20 + i * 2);
        CHECK(host_strcmp(bbuf.Data, bad_utf8_expected[i]) == 0, 21 + i * 2);
        AgentStrBufFree(&bbuf);
    }

    return 0;
}

#ifndef AGENT_NO_LIBC
int main(void) {
    int rc = run_json_tests();
    printf("JSON host unit tests rc=%d\n", rc);
    return rc;
}
#endif
