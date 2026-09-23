// SmolOS — network services switches (v5.0). Everything that answers
// the network beyond DHCP/ARP is off by default and turned on here;
// the choices persist in C:\system\services.cfg.
#ifndef SMOLOS_SERVICES_H
#define SMOLOS_SERVICES_H
void        services_init(void);                 // load + apply (call once the FS and the net are up)
int         services_get(const char *name);      // "http" "ntp" "icmp" "smb" "ssh" -> 0/1, -1 unknown
#define SERVICES_EDENIED (-3)                    // v5.4: only an Administrator may change services
int         services_set(const char *name, int on);   // saves and applies; 0 ok, -1 unknown, -2 missing, -3 denied
int         services_available(const char *name);     // 0 when the program is missing (smb/ssh)
void        services_restart(const char *name);       // v5.1: restart a daemon to read new settings
const char *services_ntp_server(void);
int         services_set_ntp_server(const char *s);  // 0, -1 bad name, -3 denied
int         services_icmp_enabled(void);
int         services_save(void);
const char *services_status(const char *name);   // one-line status for the applet
void        services_stop_all(void);             // v5.5: a clean shutdown
int         services_set_tz(int minutes);        // v5.5: time zone, minutes east of UTC; 0, -1 bad, -3 denied
int         services_tz(void);
#endif
