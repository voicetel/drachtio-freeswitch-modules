#ifndef __FLUX_PATH_HPP__
#define __FLUX_PATH_HPP__

#include <cstddef>
#include <cstdio>
#include <functional>
#include <locale>
#include <sstream>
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

  /* Whole-string parse. Classic locale rather than strtod: the host process
     owns the C locale, and a decimal-comma one would reject "0.7". */
  inline bool fluxInRange(const char* s, double lo, double hi, bool integer, double& value) {
    std::istringstream iss(s);
    iss.imbue(std::locale::classic());
    if (integer) {
      int n = 0;
      iss >> n;
      value = n;
    }
    else {
      iss >> value;
    }
    return !iss.fail() && iss.peek() == std::istringstream::traits_type::eof() && value >= lo && value <= hi;
  }

  /* Why a session cannot start, or "" when it can. Only what Deepgram
     documents as invalid is caught here, so the reason reaches the FreeSWITCH
     log at start; anything else is Deepgram's to refuse (connect_failed). */
  inline std::string fluxConfigError(int channels, const VarLookup& var) {
    /* v2 has no multichannel parameter and v1 does not serve these models */
    if (channels != 1) return "Flux accepts mono audio only; start without 'stereo'";

    static const struct { const char* name; double lo, hi; bool integer; const char* range; } limits[] = {
      { "DEEPGRAM_SPEECH_EOT_THRESHOLD", 0.5, 1.0, false, "0.5 to 1.0" },
      { "DEEPGRAM_SPEECH_EAGER_EOT_THRESHOLD", 0.3, 0.9, false, "0.3 to 0.9" },
      { "DEEPGRAM_SPEECH_EOT_TIMEOUT_MS", 500, 60000, true, "500 to 60000" }
    };
    double values[3] = { 0, 0, 0 };
    bool set[3] = { false, false, false };
    for (int i = 0; i < 3; i++) {
      const char* v = var(limits[i].name);
      if (!v || !*v) continue;
      set[i] = true;
      if (!fluxInRange(v, limits[i].lo, limits[i].hi, limits[i].integer, values[i])) {
        return std::string(limits[i].name) + " must be " + limits[i].range + ", got '" + v + "'";
      }
    }
    if (set[0] && set[1] && values[1] > values[0]) {
      return "DEEPGRAM_SPEECH_EAGER_EOT_THRESHOLD must not exceed DEEPGRAM_SPEECH_EOT_THRESHOLD";
    }
    return "";
  }

  /* Deepgram: "80ms audio chunks strongly recommended" for Flux. L16 mono. */
  inline size_t fluxChunkBytes(int sampleRate) {
    return (size_t) sampleRate * 2 * 80 / 1000;
  }

  /* Whether a TurnInfo message goes to the consumer. Update arrives about every
     250ms even in silence, so an empty one is dropped. Every other event is a
     turn state change and must get through with or without a transcript: losing
     a TurnResumed or EndOfTurn desynchronizes the consumer's turn state. */
  inline bool fluxForwardTurnInfo(const std::string& event, bool hasTranscript) {
    return hasTranscript || event != "Update";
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
    /* unchecked on purpose: v2 takes fewer values than v1, and dropping an
       unsupported one would expose what the caller asked to hide. Deepgram
       refuses it and connect_failed carries the reason. */
    fluxAddValue(path, "redact", var("DEEPGRAM_SPEECH_REDACT"));
    fluxAddValue(path, "tag", var("DEEPGRAM_SPEECH_TAG"));
    return path;
  }
}

#endif
