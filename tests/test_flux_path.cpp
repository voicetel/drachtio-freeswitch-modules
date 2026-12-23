// Host test for the Flux request path of mod_deepgram_transcribe.
#include <map>
#include <string>

#include "flux_path.hpp"
#include "test_util.h"

using namespace deepgram;

static std::string build(const char* model, const std::map<std::string, std::string>& vars) {
  return constructFluxPath(model, 8000, [&vars](const char* name) -> const char* {
    auto it = vars.find(name);
    return it == vars.end() ? nullptr : it->second.c_str();
  });
}

static const std::string base = "/v2/listen?model=flux-general-en&encoding=linear16&sample_rate=8000";

TEST("only the flux family is served on v2") {
  CHECK(isFluxModel("flux-general-en"));
  CHECK(isFluxModel("Flux"));
  CHECK(!isFluxModel("fluxion"));
  CHECK(!isFluxModel("nova-3-general"));
  CHECK(!isFluxModel(nullptr));
}

TEST("what v2 refuses, and a switch that is off, are not sent") {
  CHECK(build("flux-general-en", {}) == base);
  CHECK(build("flux-general-en", {{"DEEPGRAM_SPEECH_ENABLE_SMART_FORMAT", "true"},
                                  {"DEEPGRAM_SPEECH_ENABLE_AUTOMATIC_PUNCTUATION", "true"},
                                  {"DEEPGRAM_SPEECH_KEYWORDS", "a"},
                                  {"DEEPGRAM_SPEECH_ENDPOINTING", "300"},
                                  {"DEEPGRAM_SPEECH_EOT_THRESHOLD", ""},
                                  {"DEEPGRAM_SPEECH_NUMERALS", "false"}}) == base);
}

TEST("every option of v2") {
  CHECK(build("flux-general-multi", {{"DEEPGRAM_SPEECH_EOT_THRESHOLD", "0.8"},
                                     {"DEEPGRAM_SPEECH_EAGER_EOT_THRESHOLD", "0.4"},
                                     {"DEEPGRAM_SPEECH_EOT_TIMEOUT_MS", "5000"},
                                     {"DEEPGRAM_SPEECH_PROFANITY_FILTER", "true"},
                                     {"DEEPGRAM_SPEECH_NUMERALS", "1"},
                                     {"DEEPGRAM_SPEECH_KEYTERMS", "book a table, caf\xC3\xA9,,&x=1"},
                                     {"DEEPGRAM_SPEECH_LANGUAGE_HINTS", "en,de"},
                                     {"DEEPGRAM_SPEECH_TAG", "t"}}) ==
        "/v2/listen?model=flux-general-multi&encoding=linear16&sample_rate=8000"
        "&eot_threshold=0.8&eager_eot_threshold=0.4&eot_timeout_ms=5000&profanity_filter=true&numerals=true"
        "&keyterm=book%20a%20table&keyterm=caf%C3%A9&keyterm=%26x%3D1&language_hint=en&language_hint=de&tag=t");
}

int main() { return tu::run(); }
