#ifndef __FLUX_PATH_HPP__
#define __FLUX_PATH_HPP__

#include <cstdio>
#include <functional>
#include <string>
#include <strings.h>

/* The request path for Deepgram's Flux models, which are served on
   /v2/listen. No FreeSWITCH dependency, so it is unit tested on the host.

   v2 answers 400 to a parameter it does not know, language, smart_format,
   punctuate and interim_results among them, so only what it documents is
   sent: https://developers.deepgram.com/reference/speech-to-text/listen-flux */
namespace deepgram {

  /* looks a channel variable up; nullptr when it is not set */
  typedef std::function<const char*(const char*)> VarLookup;

  inline bool isFluxModel(const char* model) {
    return model && 0 == strncasecmp(model, "flux", 4) && (model[4] == '\0' || model[4] == '-');
  }

  inline std::string fluxEscape(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
      if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
          c == '-' || c == '_' || c == '.' || c == '~') {
        out += static_cast<char>(c);
      }
      else {
        char hex[4];
        snprintf(hex, sizeof(hex), "%%%02X", c);
        out += hex;
      }
    }
    return out;
  }

  /* one parameter for each non-empty item of a comma-separated list */
  inline void fluxAddList(std::string& path, const char* param, const char* list) {
    if (!list) return;
    std::string item;
    for (const char* p = list; ; ++p) {
      if (*p && *p != ',') {
        item += *p;
        continue;
      }
      size_t from = item.find_first_not_of(' ');
      if (from != std::string::npos) {
        size_t to = item.find_last_not_of(' ');
        path += std::string("&") + param + "=" + fluxEscape(item.substr(from, to - from + 1));
      }
      item.clear();
      if (!*p) break;
    }
  }

  inline void fluxAddValue(std::string& path, const char* param, const char* value) {
    if (value && *value) path += std::string("&") + param + "=" + fluxEscape(value);
  }

  inline bool fluxTrue(const char* v) {
    return v && (!strcasecmp(v, "true") || !strcasecmp(v, "yes") || !strcasecmp(v, "on") || !strcasecmp(v, "1"));
  }

  inline std::string constructFluxPath(const char* model, int sampleRate, const VarLookup& var) {
    std::string path = "/v2/listen?model=" + fluxEscape(model);
    path += "&encoding=linear16&sample_rate=" + std::to_string(sampleRate);

    fluxAddValue(path, "eot_threshold", var("DEEPGRAM_SPEECH_EOT_THRESHOLD"));
    fluxAddValue(path, "eager_eot_threshold", var("DEEPGRAM_SPEECH_EAGER_EOT_THRESHOLD"));
    fluxAddValue(path, "eot_timeout_ms", var("DEEPGRAM_SPEECH_EOT_TIMEOUT_MS"));
    if (fluxTrue(var("DEEPGRAM_SPEECH_PROFANITY_FILTER"))) path += "&profanity_filter=true";
    if (fluxTrue(var("DEEPGRAM_SPEECH_NUMERALS"))) path += "&numerals=true";
    fluxAddList(path, "keyterm", var("DEEPGRAM_SPEECH_KEYTERMS"));
    fluxAddList(path, "language_hint", var("DEEPGRAM_SPEECH_LANGUAGE_HINTS"));
    fluxAddValue(path, "tag", var("DEEPGRAM_SPEECH_TAG"));
    return path;
  }
}

#endif
