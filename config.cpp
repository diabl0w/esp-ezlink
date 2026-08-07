#include "config.h"
#include <Preferences.h>

Config cfg;

void configLoad() {
  Preferences p;
  p.begin("ezlink", true);
  cfg.ssid    = p.getString("ssid", "");
  cfg.pass    = p.getString("pass", "");
  cfg.btName  = p.getString("btname", "ESP32-EZLink");
  cfg.tcpPort = p.getUShort("tcpport", 2217);
  cfg.defBaud = p.getULong("baud", 115200);
  p.end();
  if (cfg.tcpPort == 0) cfg.tcpPort = 2217;       // sanitize; 0 would bind nothing
  if (cfg.defBaud == 0) cfg.defBaud = 115200;
  if (cfg.btName.length() == 0) cfg.btName = "ESP32-EZLink";
  LOGT("cfg", "ssid='%s' pass=%s bt='%s' tcp=%u defBaud=%u",
       cfg.ssid.c_str(), cfg.pass.length() ? "<set>" : "<empty>",
       cfg.btName.c_str(), cfg.tcpPort, cfg.defBaud);
}

void configSave() {
  Preferences p;
  p.begin("ezlink", false);
  p.putString("ssid", cfg.ssid);
  p.putString("pass", cfg.pass);
  p.putString("btname", cfg.btName);
  p.putUShort("tcpport", cfg.tcpPort);
  p.putULong("baud", cfg.defBaud);
  p.end();
  LOGT("cfg", "saved");
}
