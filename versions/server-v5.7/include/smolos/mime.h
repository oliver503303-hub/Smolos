// SmolOS — content types by file name extension, shared by the two web
// servers (src/kernel/httpd.c and user/daemons/httpsd/httpsd.c) so they
// always agree. Text types carry charset=utf-8. Browsers refuse module
// scripts (.mjs) and, with "X-Content-Type-Options: nosniff", classic
// scripts and style sheets served with any other type, so these must be
// right.
#ifndef SMOLOS_MIME_H
#define SMOLOS_MIME_H

static inline int smol_mime_ieq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        int x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return 0;
    }
    return *a == *b;
}

static inline const char *smol_mime_type(const char *path) {
    static const struct { const char *ext, *type; } t[] = {
        {".html", "text/html; charset=utf-8"}, {".htm", "text/html; charset=utf-8"},
        {".css", "text/css; charset=utf-8"},
        {".js", "text/javascript; charset=utf-8"}, {".mjs", "text/javascript; charset=utf-8"},
        {".json", "application/json"}, {".map", "application/json"},
        {".webmanifest", "application/manifest+json"},
        {".txt", "text/plain; charset=utf-8"}, {".md", "text/plain; charset=utf-8"},
        {".csv", "text/csv; charset=utf-8"}, {".cfg", "text/plain; charset=utf-8"},
        {".c", "text/plain; charset=utf-8"}, {".h", "text/plain; charset=utf-8"},
        {".xml", "application/xml"},
        {".png", "image/png"}, {".jpg", "image/jpeg"}, {".jpeg", "image/jpeg"}, {".gif", "image/gif"},
        {".webp", "image/webp"}, {".avif", "image/avif"}, {".svg", "image/svg+xml"},
        {".ico", "image/x-icon"}, {".bmp", "image/bmp"},
        {".woff", "font/woff"}, {".woff2", "font/woff2"}, {".ttf", "font/ttf"}, {".otf", "font/otf"},
        {".wav", "audio/wav"}, {".mp3", "audio/mpeg"}, {".ogg", "audio/ogg"}, {".oga", "audio/ogg"},
        {".m4a", "audio/mp4"}, {".flac", "audio/flac"},
        {".mp4", "video/mp4"}, {".webm", "video/webm"}, {".ogv", "video/ogg"},
        {".pdf", "application/pdf"}, {".zip", "application/zip"}, {".wasm", "application/wasm"},
    };
    const char *dot = 0;
    for (const char *p = path; *p; p++) {
        if (*p == '.') dot = p;
        else if (*p == '/' || *p == '\\') dot = 0;
    }
    if (dot)
        for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++)
            if (smol_mime_ieq(dot, t[i].ext)) return t[i].type;
    return "application/octet-stream";
}
#endif
