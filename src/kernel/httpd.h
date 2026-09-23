// SmolOS — web hosting (v5.1). The web server serves C:\www and is
// configured by C:\www\site.cfg; Control Panel > Web Hosting edits it.
#ifndef SMOLOS_HTTPD_H
#define SMOLOS_HTTPD_H
#include <stdint.h>

#define WEB_ROOT       "/www"
#define WEB_CFG_PATH   "/www/site.cfg"
#define WEB_LOG_PATH   "/system/web.log"

typedef struct {
    char     name[64];        // shown on the built-in 404 page and folder listings
    uint16_t port;            // TCP port (1..65535)
    char     home[64];        // file sent for "/" and for folders
    char     not_found[64];   // page sent (with status 404) for missing files; "" = built-in page
    int      listing;         // 1 = list folders that have no home page
    int      log;             // 1 = append every request to C:\system\web.log
    uint16_t https_port;      // v5.2: port of the secure web server (user/daemons/httpsd)
} site_cfg_t;

void        web_defaults(site_cfg_t *c);
void        web_load_config(site_cfg_t *c);          // C:\www\site.cfg, defaults for missing keys
int         web_save_config(const site_cfg_t *c);    // rewrites site.cfg (keeps the comments); 0 ok
void        web_ensure_files(void);                  // creates C:\www, README.txt, site.cfg, 404.html if missing
int         web_config_error(const site_cfg_t *c, char *msg, int cap);   // 0 = valid

void        httpd_set_enabled(int on);
void        httpd_restart(void);                     // re-read site.cfg and listen again (when on)
int         httpd_enabled(void);
const char *httpd_status(void);
void        httpd_stats(uint32_t *requests, uint32_t *errors, char *last, int cap);
uint16_t    httpd_port(void);                        // port in use (0 when off)
#endif
