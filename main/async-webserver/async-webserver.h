#ifndef ASYNC_SERVER
#define ASYNC_SERVER

#include "Arduino.h"
#include "ESPAsyncWebServer.h"
#include "ver-mgmt/ver-mgmt.h"

#ifdef ENABLE_REMOTE_LOG
#define LOG_BUFFER_SIZE 10240
#define LOG_CLEAR_THRESHOLD (LOG_BUFFER_SIZE - 256)
extern char log_buffer[LOG_BUFFER_SIZE];
extern int log_index;
#endif

extern byte C_SaveConfigHTTP;
extern byte F_ResetDevice;

extern String iniPath;

extern bool F_irReceiverCommand;
extern volatile bool startTestFlag;
extern volatile bool ReportGen;

// extern char logBuffer[LOG_BUFFER_SIZE];
extern size_t ESP_LOGIndex;

// extern "C" {
    void SetupHTTPServer(void);
    String ControlPage();
    String LivePage();
    String generateHTML();
    void sendConfigPage(AsyncWebServerRequest *request);
    String ReceiverPage();
    String cssButton(String, String);
    void configPageRoutes();
    void controlPageRoutes();
    void receiverPageRoutes();
    void setupDevSetServer();
    void logRoutes();
    void handleUpload(AsyncWebServerRequest *, String , size_t , uint8_t *, size_t, bool);
    String indexPage(String h1, String message, String button, String route);
    void generete_Testing_webpage(AsyncWebServerRequest *request);
    String indexPageTest(const String &title, const String &subtitle, const String &buttonText, const String &buttonLink);
    void generateHTMLTest(AsyncWebServerRequest *request);
    void generate_test_summary(AsyncWebServerRequest *request);
    void generate_test_report(AsyncWebServerRequest *request);
    String sendtestreport();



void setup_testing_server();

    #ifdef ENABLE_REMOTE_LOG
    void init_custom_logging();
    void web_log_print(const char *format, ...);
    #else
    #define web_log_print(fmt, ...) do { printf(fmt, ##__VA_ARGS__); fflush(stdout); } while(0)
    #endif

// }
#endif


#ifdef ENABLE_REMOTE_LOG
void service_persistent_logs();
#endif
