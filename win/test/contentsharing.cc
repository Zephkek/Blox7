#include <cstdio>
#include <string>

#include "runtime/roblox_content_sharing.h"

namespace {

int g_failures = 0;

void Expect(bool ok, const char* what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) ++g_failures;
}

std::string Copy(const char* method, const std::string& payload, bool* copied) {
  std::string text = "untouched";
  *copied = blox7::runtime::ContentSharingTextToCopy(method, payload, &text);
  return text;
}

}  // namespace

int main() {
  bool copied = false;
  std::string text =
      Copy("setClipboardText", R"({"text":"https://www.roblox.com/share?code=abc&type=FriendInvite"})", &copied);
  Expect(copied && text == "https://www.roblox.com/share?code=abc&type=FriendInvite", "setClipboardText copies its text");

  text = Copy("shareUrl", R"({"url":"https://www.roblox.com/games/1","text":"not this"})", &copied);
  Expect(copied && text == "https://www.roblox.com/games/1", "shareUrl copies its url, not its text");

  text = Copy("shareText", R"({"text":"line one\nline two é 😀"})", &copied);
  Expect(copied && text == "line one\nline two \xc3\xa9 \xf0\x9f\x98\x80", "shareText keeps new lines and unicode");

  text = Copy("shareImage", R"({"image":"rbxasset://x.png"})", &copied);
  Expect(!copied && text == "untouched", "images are not copied");

  text = Copy("shareVideo", R"({"video":"x.mp4","text":"no"})", &copied);
  Expect(!copied && text == "untouched", "videos are not copied");

  text = Copy("somethingNew", R"({"text":"no"})", &copied);
  Expect(!copied && text == "untouched", "an unknown method copies nothing");

  Copy("setClipboardText", R"({"url":"https://x"})", &copied);
  Expect(!copied, "a missing text field copies nothing");

  Copy("shareUrl", R"({"text":"https://x"})", &copied);
  Expect(!copied, "a share without a url copies nothing");

  Copy("setClipboardText", R"({"text":42})", &copied);
  Expect(!copied, "a text that is not a string copies nothing");

  Copy("setClipboardText", R"({"text":null})", &copied);
  Expect(!copied, "a null text copies nothing");

  Copy("setClipboardText", R"({"text":""})", &copied);
  Expect(!copied, "an empty text copies nothing");

  text = Copy("setClipboardText", R"({"text":"a")", &copied);
  Expect(!copied && text == "untouched", "broken json copies nothing and leaves the output alone");

  Copy("setClipboardText", R"(["text","a"])", &copied);
  Expect(!copied, "a json array copies nothing");

  Copy("setClipboardText", "", &copied);
  Expect(!copied, "an empty message copies nothing");

  const std::string too_big(blox7::runtime::kMaximumCopiedTextBytes + 1, 'a');
  text = Copy("setClipboardText", "{\"text\":\"" + too_big + "\"}", &copied);
  Expect(!copied && text == "untouched", "text over 64 KB copies nothing");

  const std::string fits(blox7::runtime::kMaximumCopiedTextBytes, 'b');
  text = Copy("setClipboardText", "{\"text\":\"" + fits + "\"}", &copied);
  Expect(copied && text == fits, "text of exactly 64 KB is copied");

  Expect(!blox7::runtime::ContentSharingTextToCopy("setClipboardText", R"({"text":"a"})", nullptr),
         "no output string copies nothing");

  std::printf("%s\n", g_failures == 0 ? "ALL PASS" : "FAILURES");
  return g_failures == 0 ? 0 : 1;
}
