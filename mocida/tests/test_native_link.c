/* Policy validation is platform-neutral. This test must not open a real URL. */
#include <stdio.h>
#include <stdlib.h>
#include <uikit/native.h>

#define CHECK(e) do { if (!(e)) { fprintf(stderr, "link check failed: %s\n", #e); return EXIT_FAILURE; } } while (0)
int main(void) {
    static const char *valid[] = {
        "https://example.test", "http://example.test:8080/docs?a=1&b=%20#part",
        "HTTPS://xn--caf-dma.test/manual", "https://[2001:db8::1]:443/"
    };
    static const char *invalid[] = {
        NULL, "", "https://", "https:///example.test", "//example.test",
        "help:install", "javascript:alert(1)", "file:///C:/private.txt",
        "shell:AppsFolder", "ftp://example.test", "https://u:p@example.test",
        "https://example.test\\path", "https://example.test\r", "https://exa mple.test",
        "https://%65xample.test", "https://host:0", "https://host:65536",
        "https://host:9999999999999999999999999999", "https://[::1", "https://host/\"quote",
        "https://.host", "https://host..test", "https://-host.test"
    };
    for (size_t i = 0; i < sizeof(valid) / sizeof(valid[0]); ++i)
        CHECK(UINative_LinkUrlAllowed(valid[i]));
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        CHECK(!UINative_LinkUrlAllowed(invalid[i]));
        CHECK(!UINative_OpenLink(invalid[i]));
    }
    return EXIT_SUCCESS;
}
