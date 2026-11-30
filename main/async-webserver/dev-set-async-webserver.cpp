#include "async-webserver/async-webserver.h"
#include "eeprom-conf/eeprom-conf.h"
#include "http-config/http-config.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "DEV_SET";

AsyncWebServer dev_set_server(8084);

static const char *dev_set_username = "devset";
static const char *dev_set_password = "devset123#@!";

String dev_set_serial_number = "";
String dev_model = "";
unsigned int dev_ssl = 0;

extern String cssStyle;
extern String cssH1line;

static String devSetButton(String route, String text)
{
  return "\
  <button \
    onclick=\"window.location.href='" +
         route + "'\" \
    style=\"\
        display: inline-block;\
        background-color: #00563c; \
        color: white; \
        text-align: center; \
        font-weight: bold;\
        width: 150px; \
        height: 50px; \
        border: none; \
        border-radius: 5px; \
        margin: 8px 0; \
        cursor: pointer;\">" +
         text + "</button>";
}

static String devSetIndexPage(String message)
{
  String html = "\
  <html lang='en'> \
  <head> \
      <meta charset='UTF-8'> \
      <meta name='viewport' content='width=device-width, initial-scale=1.0'> \
      <title>Developer Settings</title>" +
                cssStyle + "\
      <style>\
        .dev-row { display:flex; justify-content:flex-start; align-items:center; margin-bottom:10px; }\
        .dev-label { width:300px; text-align:left; font-weight:bold; }\
        .dev-input { width:175px; }\
        .dev-submit { width:100px; height:25px; margin:0.5rem; }\
        .message { color:#00563c; font-weight:bold; margin:12px 0; text-align:left; }\
      </style>\
  </head> \
  <body> \
    <h1>Developer Settings</h1></p>" +
                cssH1line + "</p>";

  if (message.length() > 0)
  {
    html += "<div class='message'>" + message + "</div>";
  }

  html += "<form action='/dev_set' method='POST' style='display:block;'>\
    <div class='dev-row'>\
      <label class='dev-label'>Serial Number</label>\
      <input class='dev-input' type='text' name='serial' value='" +
          dev_set_serial_number + "'>\
      <input class='submit-button dev-submit' type='submit' value='Submit'>\
    </div>\
  </form>";

  html += "<form action='/dev_set' method='POST' style='display:block;'>\
    <div class='dev-row'>\
      <label class='dev-label'>Model</label>\
      <input class='dev-input' type='text' name='model' value='" +
          dev_model + "'>\
      <input class='submit-button dev-submit' type='submit' value='Submit'>\
    </div>\
  </form>";

  html += "<form action='/dev_set' method='POST' style='display:block;'>\
    <div class='dev-row'>\
      <label class='dev-label'>SSL Enable</label>\
      <input class='dev-input' type='number' name='ssl_enable' min='0' max='1' step='1' value='" +
          String(dev_ssl) + "'>\
      <input class='submit-button dev-submit' type='submit' value='Submit'>\
    </div>\
  </form>";

  html += "<form action='/clear_queue' method='POST' style='display:block;'>\
    <div class='dev-row'>\
      <label class='dev-label'>Clear Tag Queue</label>\
      <input class='submit-button dev-submit' style='background-color:#a00000; width:150px;' type='submit' value='Clear Queue'>\
    </div>\
  </form>";

  html += cssH1line + "</p>";
  html += devSetButton("/", "Refresh");
  html += "</body></html>";

  return html;
}

static void syncDevSetGlobalsFromEEPROM()
{
  dev_set_serial_number = String(MyConf.E_SERIAL_NUMBER);
  dev_model = String(MyConf.E_MODEL);
  dev_ssl = MyConf.E_SSL;
}

void setupDevSetServer()
{
  syncDevSetGlobalsFromEEPROM();

  dev_set_server.on("/", HTTP_GET, [](AsyncWebServerRequest *request)
                    {
    if (!request->authenticate(dev_set_username, dev_set_password)) {
      return request->requestAuthentication();
    }
    syncDevSetGlobalsFromEEPROM();
    request->send(200, "text/html", devSetIndexPage("")); });

  dev_set_server.on("/clear_queue", HTTP_GET, [](AsyncWebServerRequest *request)
                    {
    if (!request->authenticate(dev_set_username, dev_set_password)) {
      return request->requestAuthentication();
    }
    bool cleared = http_push_clear_queue();
    syncDevSetGlobalsFromEEPROM();
    request->send(200, "text/html", devSetIndexPage(cleared ? "Queue cleared (0 EPCs remaining)" : "Failed to clear queue")); });

  dev_set_server.on("/clear_queue", HTTP_POST, [](AsyncWebServerRequest *request)
                    {
    if (!request->authenticate(dev_set_username, dev_set_password)) {
      return request->requestAuthentication();
    }
    bool cleared = http_push_clear_queue();
    syncDevSetGlobalsFromEEPROM();
    request->send(200, "text/html", devSetIndexPage(cleared ? "Queue cleared (0 EPCs remaining)" : "Failed to clear queue")); });

  dev_set_server.on("/dev_set", HTTP_POST, [](AsyncWebServerRequest *request)
                    {
    if (!request->authenticate(dev_set_username, dev_set_password)) {
      return request->requestAuthentication();
    }

    if (request->hasParam("serial", true)) {
      dev_set_serial_number = request->getParam("serial", true)->value();
      dev_set_serial_number.trim();

      strncpy(MyConf.E_SERIAL_NUMBER, dev_set_serial_number.c_str(), sizeof(MyConf.E_SERIAL_NUMBER) - 1);
      MyConf.E_SERIAL_NUMBER[sizeof(MyConf.E_SERIAL_NUMBER) - 1] = '\0';
      C_SaveConfigHTTP = 1;

      ESP_LOGI(TAG, "Serial Number saved in global variable and EEPROM config: %s", MyConf.E_SERIAL_NUMBER);
      request->send(200, "text/html", devSetIndexPage("Serial Number saved: " + String(MyConf.E_SERIAL_NUMBER)));
      return;
    }

    if (request->hasParam("model", true)) {
      dev_model = request->getParam("model", true)->value();

      strncpy(MyConf.E_MODEL, dev_model.c_str(), sizeof(MyConf.E_MODEL) - 1);
      MyConf.E_MODEL[sizeof(MyConf.E_MODEL) - 1] = '\0';
      C_SaveConfigHTTP = 1;

      ESP_LOGI(TAG, "Model saved in global variable and EEPROM config: %s", MyConf.E_MODEL);
      request->send(200, "text/html", devSetIndexPage("Model saved: " + String(MyConf.E_MODEL)));
      return;
    }

    if (request->hasParam("ssl_enable", true)) {
      int requested_val = request->getParam("ssl_enable", true)->value().toInt();
      dev_ssl = requested_val;
      MyConf.E_SSL = dev_ssl;
      C_SaveConfigHTTP = 1;

      ESP_LOGI(TAG, "SSL saved in global variable and EEPROM config: %d", MyConf.E_SSL);

      String message = "SSL saved: " + String(MyConf.E_SSL);
      request->send(200, "text/html", devSetIndexPage(message));
      return;
    }

    request->send(200, "text/html", devSetIndexPage("No value received")); });

  dev_set_server.begin();
  ESP_LOGI(TAG, "Developer Settings Server Setup complete on port 8084");
}