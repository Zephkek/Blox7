#include <cctype>
#include <cstdio>
#include <string>

#include <nlohmann/json.hpp>

#include "runtime/roblox_launch_uri.h"

namespace {

using blox7::runtime::ParseRobloxLaunchLink;
using blox7::runtime::RobloxLaunchLink;
using nlohmann::json;

constexpr char kJob[] = "0b4c6e0e-2f0e-4c5b-9d4d-0c3d4a1c2b12";
constexpr char kCode[] = "12345678901234567890123456789012";
constexpr char kAttempt[] = "&joinAttemptId=0b4c6e0e-2f0e-4c5b-9d4d-0c3d4a1c2b11&joinAttemptOrigin=PlayButton";

int g_failed;

void check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) g_failed = 1;
}

std::string encoded(const std::string& text) {
  std::string out;
  char hex[4];
  for (const unsigned char c : text) {
    if (std::isalnum(c) || std::string("-_.!~*'()").find(static_cast<char>(c)) != std::string::npos) {
      out.push_back(static_cast<char>(c));
    } else {
      std::snprintf(hex, sizeof hex, "%%%02X", c);
      out += hex;
    }
  }
  return out;
}

std::string player(const std::string& address, const std::string& more = "+browser:Chrome") {
  return "roblox-player:1+launchmode:play+gameinfo:TICKET+launchtime:1766145600000" + more +
         "+placelauncherurl:" + encoded(address) +
         "+browsertrackerid:1766145600000001+robloxLocale:es_es+gameLocale:es_es+LaunchExp:PreferInApp";
}

std::string site(const std::string& language, const std::string& request) {
  return "https://www.roblox.com" + language + "/Game/PlaceLauncher.ashx?request=" + request + kAttempt;
}

json opened(const std::string& link) {
  RobloxLaunchLink parsed;
  if (!ParseRobloxLaunchLink(link, &parsed).ok() || !parsed.request.has_value()) return {};
  json request = json::parse(parsed.request->canonical_json);
  request.erase("joinAttemptId");
  request.erase("joinAttemptOrigin");
  return request;
}

bool refused(const std::string& link) {
  RobloxLaunchLink parsed;
  return !ParseRobloxLaunchLink(link, &parsed).ok() && parsed.auth_ticket.empty();
}

}  // namespace

int main() {
  const std::string place = "&browserTrackerId=1766145600000001&placeId=155615604";
  const std::string privately = "RequestPrivateGame" + place + "&accessCode=&linkCode=" + kCode;
  const json game = {{"placeId", 155615604}};
  const json server = {{"placeId", 155615604}, {"gameInstanceId", kJob}};
  const json private_server = {{"placeId", 155615604}, {"linkCode", kCode}};

  for (const char* language : {"", "/de", "/es", "/fr", "/id", "/it", "/ja", "/ko", "/pl", "/pt", "/th", "/tr", "/vi",
                               "/ar", "/hi", "/nl", "/pt-br", "/zh_tw"}) {
    const std::string name = *language ? language + 1 : "english";
    check(opened(player(site(language, "RequestGame" + place + "&isPlayTogetherGame=false"))) == game &&
              opened(player(site(language, "RequestGameJob" + place + "&gameId=" + kJob))) == server &&
              opened(player(site(language, privately))) == private_server,
          "a game, one of its servers and a private server from the " + name + " site");
  }

  RobloxLaunchLink link;
  check(ParseRobloxLaunchLink(player(site("/es", privately)), &link).ok() && link.auth_ticket == "TICKET" &&
            link.launch_time_ms == 1766145600000,
        "the sign-in comes along");
  check(opened(player(site("", "RequestPrivateGame" + place + "&accessCode=6a6f6d6e&linkCode="))) ==
            json({{"placeId", 155615604}, {"accessCode", "6a6f6d6e"}}),
        "your own private server");
  check(opened(player(site("", "RequestGame" + place + "&referredByPlayerId=&launchData=&eventId="))) == game,
        "fields the site leaves empty");
  check(opened(player(site("", "RequestGame" + place + "&referredByPlayerId=undefined"))) == game,
        "a referrer that is no number");
  check(opened(player(site("", "RequestGameJob" + place + "&isPlayTogetherGame=false"))) == game,
        "a server join that names no server joins the game");
  check(opened(player("https://web.roblox.com/Game/PlaceLauncher.ashx?request=RequestGame" + place)) == game,
        "web.roblox.com");
  check(opened(player(site("", "RequestGame" + place), "+browser:Chrome+avatar+")) == game, "words without a value");

  check(opened("roblox://experiences/start?placeId=155615604&linkCode=" + std::string(kCode)) == private_server,
        "a private server as a short link");
  check(opened("roblox://experiences/start?placeId=155615604&launchData=100%25") ==
            json({{"placeId", 155615604}, {"launchData", "100%"}}),
        "launch data with a percent sign");
  check(opened("roblox://experiences/start?placeId=155615604&launchData=a/b") ==
            json({{"placeId", 155615604}, {"launchData", "a/b"}}),
        "launch data with a slash");
  check(opened("roblox://placeId=155615604/") == game, "a short link that ends in a slash");

  const std::string query = "/Game/PlaceLauncher.ashx?request=RequestGame" + place;
  check(refused(player("https://www.roblox.com.example.com" + query)) &&
            refused(player("https://notroblox.com" + query)) && refused(player("https://example.com/es" + query)),
        "other websites are refused");
  check(refused(player("http://www.roblox.com" + query)) && refused(player("https://www.roblox.com:8443" + query)) &&
            refused(player("https://a:b@www.roblox.com" + query)),
        "so are other ways to reach roblox.com");
  check(refused(player("https://www.roblox.com/a/b" + query)) && refused(player("https://www.roblox.com/.." + query)) &&
            refused(player("https://www.roblox.com/es/Game/Other.ashx?request=RequestGame" + place)),
        "and other pages on it");
  check(refused(player(site("", "RequestPrivateGame" + place + "&accessCode=&linkCode="))) &&
            refused(player(site("", "RequestGame&placeId="))) &&
            refused("roblox-player:1+launchmode:play+placelauncherurl"),
        "a link that names no game or no code is still refused");
  std::printf(g_failed ? "FAILED\n" : "ok\n");
  return g_failed;
}
