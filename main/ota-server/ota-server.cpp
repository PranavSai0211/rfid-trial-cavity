#include "ESPAsyncWebServer.h"
#include "ota-server/ota-server.h"
#include "async-webserver/async-webserver.h"
#include "Update.h"
#include "HTTPClient.h"
#include <esp_task_wdt.h>
#include "ota-server/ota-server.h"

AsyncWebServer ota_server(8081);

static const char *TAG = "OTASERVER";

const char *ota_username = "Iam";
const char *ota_password = "Iam_123";
const char *firmware_url = "http://<RPI_IP>:8000/firmware.bin";
bool F_canDownload;

int otaTimeout_ms = 30000;

void ota_update_from_server(const char *);

String server_url = "";

String downloadState = "Downloading";

int canUpdate = 0;


String otaPage()
{

    String OHTML = "<html lang='en'>\
<head>\
    <meta charset='UTF-8'>\
    <meta name='viewport' content='width=device-width, initial-scale=1.0'>\
    <title>Trial_Room</title>\
    <style>\
        body {\
            font-family: Arial, sans-serif;\
            background-color: #f0f0f0;\
            text-align: center;\
            padding: 50px;\
        }\
        h1 {\
            color: #333;\
        }\
        label {\
            font-size: 1.2em;\
            color: #666;\
        }\
        .submit-button {\
            background-color: #00563c;\
            color: white;\
            padding: 15px 32px;\
            text-align: center;\
            font-size: 16px;\
            border: none;\
            border-radius: 5px;\
            cursor: pointer;\
            transition: background-color 0.3s ease;\
        }\
        .submit-button:hover {\
            background-color: #45a049;\
        }\
        .container {\
            margin: auto;\
            width: 50%;\
            background-color: white;\
            padding: 20px;\
            border-radius: 10px;\
            box-shadow: 0px 0px 10px 0px rgba(0, 0, 0, 0.1);\
        }\
    </style>\
    <script>\
    function updateLabel() {\
      fetch('/downloadSTA')\
      .then(response => response.text())\
      .then(data => {\
              document.getElementById('statusLabel').innerText = data;\
            })\
      .catch(error => console.error('Error:', error));\
      }\
  updateLabel();\
  setInterval(updateLabel, 1000)</script>\
</head>\
<body>\
    <div class='container'>\
        <h1>Trial_Room Firmware Update</h1>\
        <br><br> \
        <form method='POST' action='/update' enctype='multipart/form-data'>\
            <input type='file' style='height: 50px; width:250px;' name='file'><br><br>\
            <input type='submit' class='submit-button' value='Upload'>\
        </form>\
        <br><h1 style='color: #00563c;'>-----------------------------------------------------------------------------</h1><br>\
        <form action='/url'><label>Server URL</label> \
              <input type='text' name='url' value='"+ server_url +"'> \
              <input type='submit' class='submit-button' value='Submit'></p></input>\
        </form>\
        <br><br>\
        <button class='submit-button' onclick=\"window.location.href='/download';\">Download Update</button> \
        <br><br><br><label>Status: </label><label class='labelClass' id='statusLabel' style='display: inline-block; width:500px; margin: 10px;' for='input2'>" +
                   downloadState + "</label><br>\
        <br><br>\
    </div>\
</body>\
</html>";
    return OHTML;
}

void setupOTAServer()
{
    ota_server.on("/", HTTP_GET, [](AsyncWebServerRequest *request)
                  { 
    if(!request->authenticate(ota_username, ota_password))
    {      
      return request->requestAuthentication();
    }
    request->send(200, "text/html", otaPage()); });

    ota_server.on("/update", HTTP_POST, [](AsyncWebServerRequest *request)
                  {
    // Finalize the update
    if (Update.hasError()) {
      request->send(500, "text/html", indexPage("", "Update Failed", "Return", "/"));
    } else {
      request->send(200, "text/html", indexPage("", "Update Successful", "Return", "/"));
    } }, [](AsyncWebServerRequest *request, String filename, size_t index, uint8_t *data, size_t len, bool final)
                  {
    if (!index) {
      ESP_LOGI(TAG, "Update Start: %s", filename.c_str());
      if (!Update.begin(UPDATE_SIZE_UNKNOWN)) { // Start with unknown size
        Update.printError(Serial);
      }
    }

    // Write received data to the update buffer
    if (Update.write(data, len) != len) {
      Update.printError(Serial);
    }

    if (final) { // If the upload is complete
      if (Update.end(true)) { // End the update
        ESP_LOGI(TAG, "Update Success: %u bytes", index + len);
      } else {
        Update.printError(Serial);
      }
    } });

    ota_server.on("/download", HTTP_GET, [](AsyncWebServerRequest *request)
                  {
        if (server_url != "")
              {
                F_canDownload = true;
                request->redirect("/");
                }
        else{
            F_canDownload = false;
            request->send(200, "text/html", indexPage("", "Server URL not found", "Return", "/"));
            } });

    ota_server.on("/downloadSTA", HTTP_GET, [](AsyncWebServerRequest *request)
                  { 
    switch (canUpdate)
    {
    case (0):
        downloadState = "";
        break;
    case (3):
        downloadState = "Download in Progress";
        break;
    case (2):
        downloadState = "Download Failed";
        break;
    case (1):
        downloadState = "Download Complete! Restart Device to Upgrade.";
        break;
    default:
        downloadState = "Error";
        break;
    }
                    
    request->send(200, "text/html", downloadState); });

    ota_server.on("/url", HTTP_GET, [](AsyncWebServerRequest *request)
                  {
    // Check if the "url" parameter is present in the query string
    if (request->hasParam("url")) {
      server_url = request->getParam("url")->value();  // Get the URL value
      ESP_LOGI(TAG, "Received URL: %s", server_url.c_str());
      request->send(200, "text/html", indexPage("","URL received: " + server_url, "Return", "/"));
    } else {
      request->send(400, "text/plain", indexPage("","URL parameter is missing", "Return", "/"));
    } });

    ota_server.begin();
    ESP_LOGI(TAG, "OTA Server Setup complete");
}

void ota_update_from_server(const char *url)
{
    HTTPClient http;

    ESP_LOGI(TAG, "Starting OTA update...");

    http.begin(url); // Connect to the URL of the binary
    int httpCode = http.GET();

    if (httpCode == HTTP_CODE_OK)
    {
        int contentLength = http.getSize();  
        bool canBegin = Update.begin(contentLength); // Start with max available size

        if (canBegin)
        {
            ESP_LOGI(TAG, "Begin OTA...");
            WiFiClient *client = http.getStreamPtr();
            // client->setConnectionTimeout(2000);
            client->setTimeout(5000);

            canUpdate = 3;
            size_t written = Update.writeStream(*client);

            if (written == contentLength)
            {
                ESP_LOGI(TAG, "Written : %d successfully", written);

            }
            else
            {
                ESP_LOGI(TAG, "Written Only : %d / %d : %d %%", written, contentLength, ((written/contentLength)*100));

                canUpdate = 2;
            }

            if (Update.end())
            {
                ESP_LOGI(TAG, "OTA done!");
                if (Update.isFinished())
                {
                    ESP_LOGI(TAG, "Update successfully completed.");
                    canUpdate = 1;
                }
                else
                {
                    ESP_LOGE(TAG, "Update not finished? Something went wrong!");
                    canUpdate = 2;
                }
            }
            else
            {
                ESP_LOGE(TAG, "Error Occurred. Error #: %u", Update.getError());
                canUpdate = 2;
                return;
            }
        }
        else
        {
            ESP_LOGE(TAG, "Not enough space to begin OTA");
            canUpdate = 2;
        }
    }
    else
    {
        ESP_LOGE(TAG, "Error on HTTP request. HTTP Code: %d", httpCode);
        canUpdate = 2;
    }

    http.end();
}
