#ifndef OTA_SERVER
#define OTA_SERVER

#include "ver-mgmt/ver-mgmt.h"

extern int canUpdate;
extern bool F_canDownload;
extern String server_url;



#ifdef ENABLE_OTA

// extern "C" {
    void setupOTAServer();
    void ota_update_from_server(const char *);
// }

#endif


#endif